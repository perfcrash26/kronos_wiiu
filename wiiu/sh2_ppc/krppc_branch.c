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
   const int P = J.P, nc = J.ncold, tag = J.tag, src = J.abus_src;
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
   J.tag = tag;
   J.abus_src = src;   /* (J.abus_known stays as the dry run left it) */
   memcpy(mirror, mir, sizeof(mir));
   return c ? dk : -1;
}

/* the open-row check of one RAM for a constant address */
static void emit_row_const(int low, u32 addr)
{
   const u32 var = A(low ? (void *)&lastLWRamBankCol : (void *)&lastHWRamBankCol);
   const u32 row = low ? (addr >> 11) & 0x1FF : (addr >> 10) & 0x3FF;
   int s;

   ppc_lis(12, HA16(var));
   ppc_lwz(6, 12, LO16(var));
   ppc_cmplwi(6, row);
   s = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_li(5, row);
   ppc_stw(5, 12, LO16(var));
   ppc_addi(RCYC, RCYC, low ? 4 : 2);
   patch(s, J.P);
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

/* the last instruction of b is a branch: 1 when it was compiled, 0 when its handler must run */
int emit_branch(krblk *b, int k, u32 insn, u32 pc)
{
   const int m = (insn >> 8) & 15;
   const s32 d8 = (s8)(insn & 0xFF);
   s32 d12 = insn & 0xFFF;
   int cond = 0, delay = 1, dyn = 0, call = 0, rts = 0, nt = -1, dk = -1, c, nodni, low, s;
   u32 tgt = 0;
   cold_rec *r;
   int mir_nt[MIRROR_REGS];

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
   if (insn == 0xAFFE)   /* SH2InfiniteLoop */
      return 0;
   if (delay && !dyn && word_at(tgt - 2) == 0x001B)
      return 0;   /* SH2KronosNotifyInterrupt during the delay slot would step regs.PC (= target - 2) over a sleep */
   if (delay && (dk = dslot_kind(b, dyn)) < 0)
      return 0;

   TAG(BODY);
   if (cond)
   {
      LDX(9, OFF_SR);
      ppc_andi(0, 9, 1);
      nt = bc_fwd(cond == 1 ? BO_TRUE : BO_FALSE, BI_CR0_EQ);   /* bt: T == 0, bf: T == 1 fall through */
   }
   memcpy(mir_nt, mirror, sizeof(mir_nt));
   if (!delay)
   {
      ppc_addi(RCYC, RCYC, 3);
      end_link(tgt, 0);
   }
   else
   {
      ppc_addi(RCYC, RCYC, 2);
      if (call)
      {
         // if (interruptReturnAddress != 0) branchDepth++; PR = PC + 4
         LDX(0, OFF_IRA);
         ppc_cmpwi(0, 0);
         s = bc_fwd(BO_TRUE, BI_CR0_EQ);
         ppc_lha(3, RCTX, OFF_BDEPTH);
         ppc_addi(3, 3, 1);
         ppc_sth(3, RCTX, OFF_BDEPTH);
         patch(s, J.P);
         li32(3, pc + 4);
         STX(3, OFF_PR);
      }
      if (dyn)
      {
         // the target, read before the delay slot runs; regs.PC = target - 2 while it runs
         if (k == KRK_braf || k == KRK_bsrf)
         {
            LD(3, m);
            li32(4, pc + 2);
            ppc_add(3, 3, 4);
         }
         else
         {
            if (k == KRK_rts)
               LDX(3, OFF_PR);
            else
               LD(3, m);
            ppc_addi(3, 3, -2);
         }
         STX(3, OFF_PC);
      }
      // the fetch: SH2MappedMemoryReadWord (SH2UpdateABusAccess, the open row, the word)
      TAG(MEM);
      low = b->area == KRBLK_AREA_LWRAM;
      if (J.abus_known && J.abus_src >= 0)
         J.cold[J.abus_src].flag = 1;   /* the fetch counts on the flag */
      if (!J.abus_known)
      {
         ppc_lbz(0, RCTX, OFF_ABUS);
         ppc_cmpwi(0, 0);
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
         li32(5, (pc + 2) & 0xFFFFF);
         ppc_lhzx(3, low ? RLW : RHW, 5);
         ppc_cmplwi(3, b->dslot);
         r = cold_new(DELAY_RUN, bc_fwd(BO_FALSE, BI_CR0_EQ));
         r->pc = tgt - 2;
         r->dyn = dyn;
         r->rts = rts;
         r->addr = pc + 2;
      }
      // the delay slot
      J.pc_mem = dyn;
      c = emit_native(dk, b->dslot, tgt - 2);
      J.pc_mem = 0;
      TAG(BODY);
      ppc_addi(RCYC, RCYC, c);
      nodni = sets_dni(dk);
      if (rts)
      {
         TAG(TEST);
         LDX(0, OFF_IRA);
         ppc_cmpwi(0, 0);
         r = cold_new(RTS_TAIL, bc_fwd(BO_FALSE, BI_CR0_EQ));
         r->dni = nodni;
      }
      if (dyn)
      {
         // regs.PC (target - 2 unless C changed it) steps over the delay slot, as its handler does
         TAG(STUB);
         LDX(4, OFF_PC);
         ppc_addi(4, 4, 2);
         STX(4, OFF_PC);
         if (nodni)
         {
            ppc_li(0, 1);
            ppc_stb(0, RCTX, OFF_DNI);
         }
         prof_exit(KRX_DYN);
         jmp_abs(cc_base + stub_exit * 4, 0);
      }
      else
         end_link(tgt, nodni);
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
   patch(r->site, J.P);
   mirror_reset();
   J.pcur = r->pmeta;
   switch (r->type)
   {
   case MEM_COLD:
      emit_mem_cold(r);
      break;
   case EXIT_PC:
      TAG(STUB);
      prof_exit(r->pcause);
      exit_pc(r->pc, r->dni);
      break;
   case EXIT_MEM:
      TAG(STUB);
      prof_exit(r->pcause);
      jmp_abs(cc_base + stub_exit * 4, 0);
      break;
   case EXIT_LINK:
      TAG(STUB);
      prof_exit(r->pcause);
      li32(3, link_rec(r->k));
      li32(4, r->pc);
      STX(4, OFF_PC);
      if (r->dni)
      {
         ppc_li(0, 1);
         ppc_stb(0, RCTX, OFF_DNI);
      }
      jmp_abs(cc_base + stub_exit_ret * 4, 0);
      break;
   case DELAY_FETCH:
   case DELAY_RUN:
      // the delay slot in C, as SH2delay (regs.PC = target - 2), then back to the loop
      TAG(CALL);
      if (r->type == DELAY_RUN)
         ppc_mr(4, 3);
      if (!r->dyn)
      {
         li32(6, r->pc);
         STX(6, OFF_PC);
      }
      li32(5, r->addr);
      if (r->type == DELAY_FETCH)
      {
         ppc_mr(4, 5);
         call_fn((void *)krppc_delay_fetch, KRPPC_SIG_RD32);
      }
      else
         call_fn((void *)krppc_delay_run, KRPPC_SIG_WR32);
      if (r->rts)
         call_fn((void *)krppc_rts_tail, KRPPC_SIG_CTX);
      TAG(STUB);
      prof_exit(r->pcause);
      jmp_abs(cc_base + stub_exit * 4, 0);
      break;
   case RTS_TAIL:
      TAG(CALL);
      LDX(4, OFF_PC);
      ppc_addi(4, 4, 2);
      STX(4, OFF_PC);
      if (r->dni)
      {
         ppc_li(0, 1);
         ppc_stb(0, RCTX, OFF_DNI);
      }
      call_fn((void *)krppc_rts_tail, KRPPC_SIG_CTX);
      TAG(STUB);
      prof_exit(r->pcause);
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
   int skip[6], ns = 0, i, s, sh = -1;

   for (i = 0; i < 8; i++)
      if (cpi == 1 << i)
         sh = i;
   TAG(BODY);
   if (ds)
   {
      const u32 da = b->pc + 2 * (u32)b->n;   /* the delay slot */
      ppc_lbz(0, RCTX, OFF_ABUS);
      ppc_cmpwi(0, 0);
      skip[ns++] = bc_fwd(BO_TRUE, BI_CR0_EQ);
      if (b->area != KRBLK_AREA_BIOS)
      {
         const int low = b->area == KRBLK_AREA_LWRAM;
         const u32 var = A(low ? (void *)&lastLWRamBankCol : (void *)&lastHWRamBankCol);
         ppc_lis(12, HA16(var));
         ppc_lwz(6, 12, LO16(var));
         ppc_cmplwi(6, low ? (da >> 11) & 0x1FF : (da >> 10) & 0x3FF);
         skip[ns++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
         li32(5, da & 0xFFFFF);
         ppc_lhzx(3, low ? RLW : RHW, 5);
         ppc_cmplwi(3, b->dslot);
         skip[ns++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
      }
   }
   ppc_cmplw(RCYC, RBUD);
   skip[ns++] = bc_fwd(BO_FALSE, BI_CR0_LT);
   ppc_subf(5, RCYC, RBUD);
   ppc_addi(5, 5, -1);
   if (sh >= 0)
      ppc_srwi(5, 5, sh);
   else
   {
      ppc_li(6, cpi);
      ppc_divwu(5, 5, 6);
   }
   LD(3, rn);
   ppc_addi(4, 3, -1);
   ppc_cmplw(4, 5);
   s = bc_fwd(BO_FALSE, BI_CR0_LT);
   ppc_mr(5, 4);
   patch(s, J.P);
   ppc_cmpwi(5, 0);
   skip[ns++] = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_subf(3, 5, 3);
   ST(3, rn);
   if (sh >= 0)
      ppc_slwi(6, 5, sh);
   else
      ppc_mullw(6, 5, 6);
   ppc_add(RCYC, RCYC, 6);
   LDX(9, OFF_SR);
   ppc_rlwinm(9, 9, 0, 0, 30);
   STX(9, OFF_SR);
   if (krl_on)   /* ledger: collapses, iterations */
   {
      lis_addr(12, A(m0cnt));
      ppc_lwz(0, 12, 0);
      ppc_addi(0, 0, 1);
      ppc_stw(0, 12, 0);
      ppc_lwz(0, 12, 4);
      ppc_add(0, 0, 5);
      ppc_stw(0, 12, 4);
   }
   for (i = 0; i < ns; i++)
      patch(skip[i], J.P);
   mirror_reset();   /* the paths join */
}
