/*  Wii U port of Kronos: memory accesses of the SH-2 to PowerPC recompiler (krppc.c). The inline High Work RAM path
    of a load or store (address, alignment, bus flag and code-page tests, the open-row cycles), the shared
    out-of-line stubs per access (Low Work RAM, else the call of the memory function and the stop test after it),
    and the out-of-line part of each access in a block.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

//////////////////////////////////////////////////////////////////////////////
// Memory access, as SH2MappedMemoryRead/Write* do it with the SH-2 cache emulation off (memory.c): for High
// and Low Work RAM (any mirror, 0x0... and 0x2...) SH2UpdateABusAccess(1), the open-row check of that RAM
// (one global row per RAM, also moved by the other CPU and by DMA: +2 cycles High, +4 Low on a change), the
// access; a store first does SH2WriteNotify, which changes nothing when neither CPU's table has anything but
// decode on that 256-byte page (krblk_codepg). Everything else, and the cases above that would do more (the
// bus flag not yet set, a code page, an unaligned address), calls the memory function itself with regs.PC
// at this instruction, as in the handler.
//
// High Work RAM is done inline. The rest goes out of line to a shared stub per access (stub_mem): Low Work RAM
// there, else the call of C. After a call of C the stub tests whether the block was discarded (a hook planted
// by an interrupt, a store into its code) or the bus flag is clear: then it sets the budget register to 0, so
// that the loop test after the instruction leaves (every memory instruction that is not the last of its block
// is followed by that test). The bus flag is only cleared by C (SCU DMA, the cache emulation), so after one
// access of a block and until the next call of C it is known to be set and is not tested again.

static void *const rd_fn[5] = { NULL, (void *)SH2MappedMemoryReadByte, (void *)SH2MappedMemoryReadWord, NULL,
                                (void *)SH2MappedMemoryReadLong };
static void *const wr_fn[5] = { NULL, (void *)SH2MappedMemoryWriteByte, (void *)SH2MappedMemoryWriteWord, NULL,
                                (void *)SH2MappedMemoryWriteLong };
static const int rd_sig[5] = { 0, KRPPC_SIG_RD8, KRPPC_SIG_RD16, 0, KRPPC_SIG_RD32 };
static const int wr_sig[5] = { 0, KRPPC_SIG_WR8, KRPPC_SIG_WR16, 0, KRPPC_SIG_WR32 };

/* the open-row check of one RAM for the address in a */
static void emit_row(int low, int a)
{
   const u32 var = A(low ? (void *)&lastLWRamBankCol : (void *)&lastHWRamBankCol);
   const int row = rget(X8), open = rget(X9);
   int s, base = RROW, off = 0;

   if (low)
      ppc_rlwinm(row, a, 21, 23, 31);   /* (addr >> 11) & 0x1FF */
   else
      ppc_rlwinm(row, a, 22, 22, 31);   /* (addr >> 10) & 0x3FF */
   if (low)
   {
      base = rget(XF);
      ppc_lis(base, HA16(var));
      off = LO16(var);
   }
   ppc_lwz(open, base, off);
   ppc_cmplw(row, open);
   s = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_stw(row, base, off);
   ppc_addi(RCYC, RCYC, low ? 4 : 2);
   patch(s, J.P);
   rput2(row, open);
   if (low)
      rput(base);
}

/* the page-tag bits that send a store of CPU cpu to C: code of either CPU (a store must discard the other CPU's
   blocks too: SH2WriteNotify) and the other CPU's watch bit (the span scheduler: kr_after_write). The Low Work RAM stub is shared
   by both CPUs and takes all four bits (a CPU's store into a page only it watches goes through C for nothing; Low
   Work RAM exchanges are rare). The watch bits stay 0 unless kr_sched is 2. */
static u32 pg_mask(int cpu)
{
   return KRBLK_PG_CODE | (cpu ? KRBLK_PG_WATCH_M : KRBLK_PG_WATCH_S);
}

/* branch sites (to the caller's slow path) when the address in a is not in this RAM, the address is not aligned, the
   bus flag is not set yet (unless known), or for a store the page tag has a bit of pgmask (krblk.h: the code bits;
   fixed per CPU when the store is compiled, so the scheduler can add the other CPU's watch bit) */
static int ram_test(int low, int size, int store, int abus, u32 pgmask, int *sites, int a)
{
   const u32 align = size == 4 ? 3 : size - 1;
   const int z = rget(X0);
   int n = 0;

   if (size == 1)
   {
      if (low)
      {
         ppc_xoris(z, a, 0x0020);
         ppc_andis(z, z, 0xCFF0);         /* (addr & 0xCFF00000) == 0x00200000 */
      }
      else
      {
         ppc_xoris(z, a, 0x0600);
         ppc_andis(z, z, 0xCE00);         /* (addr & 0xCE000000) == 0x06000000 */
      }
   }
   else if (low)
   {
      // the same and the alignment in one test: rotated left by 12, the top 12 bits are at the bottom and
      // the two low bits at 0x2000/0x1000
      ppc_rotlwi(z, a, 12);
      ppc_xori(z, z, 0x002);
      ppc_andi(z, z, 0xCFF | (align << 12));
   }
   else
   {
      // rotated left by 8: the top byte at the bottom, the two low bits at 0x200/0x100
      ppc_rotlwi(z, a, 8);
      ppc_xori(z, z, 0x06);
      ppc_andi(z, z, 0xCE | (align << 8));
   }
   sites[n++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
   if (abus)
   {
      ppc_lbz(z, RCTX, OFF_ABUS);
      ppc_cmpwi(z, 0);
      sites[n++] = bc_fwd(BO_TRUE, BI_CR0_EQ);
   }
   if (store)
   {
      const u32 pg = A(krblk_codepg) + (low ? 0 : 0x1000);
      const int page = rget(X11), tab = rget(XF);
      ppc_rlwinm(page, a, 24, 20, 31);    /* (addr >> 8) & 0xFFF */
      ppc_lis(tab, HA16(pg));
      ppc_addi(tab, tab, LO16(pg));
      ppc_lbzx(z, tab, page);
      rput2(page, tab);
      ppc_andi(z, z, pgmask);
      sites[n++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
   }
   rput(z);
   return n;
}

/* one RAM's access at the address in a: load (value sign-extended to v) or store v */
static void ram_access(int low, int size, int store, int a, int v)
{
   const int base = low ? RLW : RHW;
   int off;

   emit_row(low, a);
   off = rget(X11);
   ppc_rlwinm(off, a, 0, 12, 31);
   if (store)
   {
      if (size == 1)
         ppc_stbx(v, base, off);
      else if (size == 2)
         ppc_sthx(v, base, off);
      else
         ppc_stwx(v, base, off);
   }
   else if (size == 1)
   {
      ppc_lbzx(v, base, off);
      ppc_extsb(v, v);
   }
   else if (size == 2)
      ppc_lhax(v, base, off);
   else
      ppc_lwzx(v, base, off);
   rput(off);
}

/* the shared stubs: XA the address, XB the value (store), XC regs.PC for the call; back with XV the value (load).
   flag 0: after C only a discarded block stops the run, not a clear bus flag (nothing after the access counts on it:
   the interpreter does not stop there either). Not checked (krppc_reg.h). */
void emit_mem_stub(int size, int store, int flag)
{
   int sites[8], ns, i, s;

   TAG(MEM);
   ns = ram_test(1, size, store, 1, KRBLK_PG_CODE | KRBLK_PG_WATCH_M | KRBLK_PG_WATCH_S, sites, XA);   /* shared by both CPUs */
   ram_access(1, size, store, XA, store ? XB : XV);
   ppc_blr();
   for (i = 0; i < ns; i++)
      patch(sites[i], J.P);
   // the memory function, as the handler calls it
   TAG(CALL);
   STX(XC, OFF_PC);
   ppc_mflr(X0);
   ppc_stw(X0, 1, FRAME_T1);
   if (store)
   {
      if (size == 1)
         ppc_rlwinm(XB, XB, 0, 24, 31);
      else if (size == 2)
         ppc_rlwinm(XB, XB, 0, 16, 31);
   }
   STX(RCYC, OFF_CYC);
   ppc_mr(XV, RCTX);
   li32(XF, fn_addr(store ? wr_fn[size] : rd_fn[size], store ? wr_sig[size] : rd_sig[size]));
   ppc_mtctr(XF);
   ppc_bctrl();
   LDX(RCYC, OFF_CYC);
   LDX(RBUD, OFF_TGT);
   if (!store && size == 1)
      ppc_extsb(XV, XV);
   else if (!store && size == 2)
      ppc_extsh(XV, XV);
   // a block discarded (krppc_stop: maybe this one), or the bus flag clear: the loop test after the
   // instruction leaves
   ppc_lis(XF, HA16(A(&krppc_stop)));
   ppc_lbz(X0, XF, LO16(A(&krppc_stop)));
   if (flag)
   {
      ppc_lbz(X8, RCTX, OFF_ABUS);
      ppc_cntlzw(X8, X8);
      ppc_srwi(X8, X8, 5);
      ppc_or_(X0, X0, X8);
   }
   else
      ppc_cmpwi(X0, 0);
   s = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_li(RBUD, 0);
   ppc_li(X0, 0);
   ppc_stb(X0, XF, LO16(A(&krppc_stop)));
   patch(s, J.P);
   ppc_lwz(X0, 1, FRAME_T1);
   ppc_mtlr(X0);
   ppc_blr();
}

/* XA (and XB of a store) are given back; a load returns XV, held */
static int emit_mem(int size, int store)
{
   int sites[8], ns, i, v;
   cold_rec *r;

   TAG(MEM);
   if (J.abus_known && J.abus_src >= 0)
      J.cold[J.abus_src].flag = 1;   /* this access counts on the flag the last one left */
   rcall(store ? XBIT(XA) | XBIT(XB) : XBIT(XA));   /* the slow path calls C */
   rget(XA);   /* the fast path */
   v = rget(store ? XB : XV);
   ns = ram_test(0, size, store, !J.abus_known, pg_mask(J.b->cpu), sites, XA);
   ram_access(0, size, store, XA, v);
   rput(XA);
   if (store)
      rput(v);
   r = cold_new(MEM_COLD, sites[0]);
   for (i = 1; i < ns; i++)
      r->slow[r->nslow++] = sites[i];
   r->size = size;
   r->store = store;
   r->pc = J.pc;
   r->dyn = J.pc_mem;
   r->ret = J.P;
   J.slow = 1;
   J.abus_known = 1;
   J.abus_src = (int)(r - J.cold);
   mirror_reset();   /* the slow path joins here */
   TAG(BODY);
   return v;
}

/* load size bytes from the address in XA (held; given back); returns XV, held: the value, sign-extended */
int emit_load(int size)
{
   return emit_mem(size, 0);
}

/* store the low size bytes of XB to the address in XA (both held; given back) */
void emit_store(int size)
{
   emit_mem(size, 1);
}

/* the out-of-line part of an access: to the shared stub, and back. XA and XB are live from the block, XV live back
   into it. */
void emit_mem_cold(const cold_rec *r)
{
   int i, back, p;

   for (i = 0; i < r->nslow; i++)
      patch(r->slow[i], J.P);
   TAG(MEM);
   rget(XA);
   if (r->store)
      rget(XB);
   if (r->dyn)
      p = get_x(XC, OFF_PC);
   else
   {
      p = rget(XC);
      li32(p, r->pc);
   }
   if (r->second)
   {
      // the budget 0: the first read stopped the run. The stub loads the budget again, so krppc_stop is set again for it
      const int z = rget(X0), f = rget(XF);
      int s;
      ppc_cmpwi(RBUD, 0);
      s = bc_fwd(BO_FALSE, BI_CR0_EQ);
      ppc_li(z, 1);
      ppc_lis(f, HA16(A(&krppc_stop)));
      ppc_stb(z, f, LO16(A(&krppc_stop)));
      patch(s, J.P);
      rput2(z, f);
   }
   rcall(XBIT(XA) | XBIT(p) | (r->store ? XBIT(XB) : 0));
   jmp_abs(cc_base + (r->flag || !krppc_bus_fix ? stub_mem : stub_mem_nf)[r->store][r->size] * 4, 1);
   back = b_fwd();
   patch(back, r->ret);
}
