/*  Wii U port of Kronos: the SH-2 to PowerPC recompiler. What it does is in krppc.h, the block rules in krblk.h.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later). It follows the code generator of our
    Yabause Wii U port (sh2_ppc/sh2ppc.c there: stubs, native instruction sequences, code cache), cut down to
    what is bit-exact with Kronos's interpreter. The instruction encoders in ppcemit/ come from the nullDC4Wii /
    nulldc_wiiu emitter (MIT licence, see ppcemit/LICENSE.nulldc).
*/

#include "krppc_int.h"
#include "threads.h"

/* Patching the jumps between blocks (chaining). -DKRPPC_LINK=0 turns it off. */
#ifndef KRPPC_LINK
#define KRPPC_LINK 1
#endif

int krppc_active;
/* mac.l / mac.w as PowerPC code (emit_mac); 0: by their handlers, as before (A/B, bench jitmac=0).
   -DKRPPC_MAC=0 sets the default. */
#ifndef KRPPC_MAC
#define KRPPC_MAC 1
#endif
int krppc_native_mac = KRPPC_MAC;
int krppc_bus_fix = 1, krppc_count_loops = 1;   /* see krppc.h */
krppc_jc_ent krppc_jc[2][KRPPC_JC_N] __attribute__((aligned(32)));
int krppc_jump_cache = 1;
u8 krppc_stop;  /* set when a compiled block is discarded; the memory stubs test and clear it after C */
u64 krppc_stats[16];
u8 kind[0x10000];
static int krppc_test;   /* core 13: a running block is discarded now and then after its first instruction */

//////////////////////////////////////////////////////////////////////////////
// Emission buffer: a block is written here, then copied to the code cache at a place fixed beforehand.

krppc_emitter J;

/* Context fields mirrored in scratch registers: mirror[r] is the offset in SH2_struct of a field (a general
   register, SR, GBR, VBR, MACH, MACL, PR) whose value r0/r3-r12 holds since generated code loaded or stored it
   there, or -1. A load of that field into that register is then left out. Every emitted instruction is decoded
   and kills the mirror of the register it writes (and of the context field it stores to); a call kills them
   all, and so does every point where paths join with different contents (after a memory access, whose slow
   path calls C). The fields are only written by generated code and by C. */
int mirror[MIRROR_REGS];

static void mirror_kill_off(int off, int size)
{
   int i;
   for (i = 0; i < MIRROR_REGS; i++)
      if (mirror[i] >= 0 && mirror[i] < off + size && off < mirror[i] + 4)
         mirror[i] = -1;
}

static void mirror_kill(int r)
{
   if (r >= 0 && r < MIRROR_REGS)
      mirror[r] = -1;
}

/* what a PowerPC instruction writes: kill those mirrors */
static void mirror_insn(u32 insn)
{
   const int op = insn >> 26, rd = (insn >> 21) & 31, ra = (insn >> 16) & 31, rb = (insn >> 11) & 31;
   const int xo = (insn >> 1) & 0x3FF;

   switch (op)
   {
   case 7: case 12: case 13: case 14: case 15:        /* mulli addic addic. addi addis */
   case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43:   /* loads (and with update) */
      mirror_kill(rd);
      if (op & 1 && op >= 32)
         mirror_kill(ra);
      break;
   case 20: case 21: case 23:                         /* rlwimi rlwinm rlwnm */
   case 24: case 25: case 26: case 27: case 28: case 29:   /* ori oris xori xoris andi. andis. */
      mirror_kill(ra);
      break;
   case 36: case 38: case 44:                         /* stw stb sth */
   case 37: case 39: case 45:                         /* with update */
      if (ra == 31)   /* RCTX */
         mirror_kill_off((s32)(s16)insn, op >= 44 ? 2 : op >= 38 ? 1 : 4);
      if (op & 1)
         mirror_kill(ra);
      break;
   case 18:                                           /* b, bl */
   case 16:                                           /* bc, bcl */
      if (insn & 1)
         mirror_reset();
      break;
   case 19:                                           /* bclr(l), bcctr(l), cr ops */
      if (insn & 1)
         mirror_reset();
      break;
   case 31:
      switch (xo)
      {
      case 0: case 32: case 144: case 467:            /* cmp cmpl mtcrf mtspr */
         break;
      case 151: case 215: case 407: case 183: case 247: case 439:   /* stwx stbx sthx (and with update) */
         if (ra == 31 || rb == 31)   /* RCTX */
            mirror_reset();
         break;
      case 19: case 339:                              /* mfcr mfspr */
      case 23: case 87: case 279: case 343: case 55: case 119: case 311: case 375:   /* indexed loads */
         mirror_kill(rd);
         break;
      case 28: case 60: case 444: case 316: case 124: case 954: case 922: case 26: case 824:
      case 24: case 536: case 792: case 412: case 476: case 284:   /* logical, shifts: rA */
         mirror_kill(ra);
         break;
      default:                                        /* arithmetic: rD */
         mirror_kill(rd);
         break;
      }
      break;
   case 10: case 11:                                  /* cmpli cmpi */
      break;
   default:                                           /* anything else: forget everything */
      mirror_reset();
      break;
   }
}

void krppc_emit_word(u32 insn)
{
   krppc_rc_word(insn);
   mirror_insn(insn);
   if (J.P < BUF_WORDS)
   {
      MEAS_WORD(insn);
      J.buf[J.P++] = insn;
   }
   else
      J.overflow = 1;
}

//////////////////////////////////////////////////////////////////////////////
// Code cache

u32 *cc_host;
u32 cc_base;          /* its address as generated code sees it */
u32 cc_words;
u32 cc_used;
int cc_state;         /* 0 not tried, 1 ready, -1 not available */
/* read by the entry stub: the addresses of High and Low Work RAM, lastHWRamBankCol (VARS_BYTES) */
#ifdef KRPPC_LAYOUT_STRESS
/* test build (make KRPPC_LAYOUT_STRESS=1): vars at 0x....7FF8, so vars + 8 has another high-adjusted half than
   vars itself, as one test build's link placed it */
static u32 vars_pad[0x18000 / 4];
u32 *vars;
void vars_init(void)
{
   vars = (u32 *)((((uintptr_t)vars_pad + 0xFFFF) & ~(uintptr_t)0xFFFF) + 0x8000 - 8);
}
#else
u32 vars[4];
void vars_init(void) { }
#endif
u32 stub_run, stub_exit, stub_exit_ret, stub_exit_pc, stub_call;   /* word indices */
u32 stub_jump[2][2];
u32 stub_mem[2][5];   /* [store][size]: the out-of-line part of a memory access */
u32 stub_mem_nf[2][5];   /* the same without the bus-flag stop (no later access counts on the flag) */

/* the full address v in d (see LO16 / HA16 in krppc_int.h) */
void lis_addr(int d, u32 v)
{
   ppc_lis(d, HA16(v));
   if (LO16(v))
      ppc_addi(d, d, LO16(v));
}

void li32(int d, u32 v)
{
   if ((s32)v >= -32768 && (s32)v <= 32767)
      ppc_li(d, v);
   else
   {
      ppc_lis(d, v >> 16);
      if (v & 0xFFFF)
         ppc_ori(d, d, v & 0xFFFF);
   }
}

void patch(int site, int target)
{
   s32 off = (target - site) * 4;

   if (site >= BUF_WORDS)
      return;
   if ((J.buf[site] >> 26) == 18)
      J.buf[site] = (J.buf[site] & ~0x03FFFFFCu) | ((u32)off & 0x03FFFFFC);
   else
      J.buf[site] = (J.buf[site] & ~0xFFFCu) | ((u32)off & 0xFFFC);
}

cold_rec *cold_new(int type, int site)
{
   cold_rec *c;

   if (J.ncold == COLD_MAX)
   {
      J.overflow = 1;
      return &J.cold[0];
   }
   c = &J.cold[J.ncold++];
   memset(c, 0, sizeof(*c));
   c->type = type;
   c->site = site;
   MEAS_COLD_NEW(c);
   return c;
}

//////////////////////////////////////////////////////////////////////////////
// Stubs

/* jump(target PC = r4) of CPU cpu: the loop test (not with dni: the slot set doNotInterrupt, the interpreter's loop passes
   without it), then the code the jump cache has for the target; a miss goes back to C with KRPPC_REC_JUMP */
static void emit_jump_stub(int cpu, int dni)
{
   const u32 tab = A(krppc_jc[cpu]);   /* 8-byte aligned: tab + 4 has the high half of tab */
   int miss;

   stub_jump[cpu][dni] = J.P;
   if (!dni)
   {
      TAG(TEST);
      ppc_cmplw(RCYC, RBUD);
      patch(bc_fwd(BO_FALSE, BI_CR0_LT), stub_exit_pc);
   }
   TAG(STUB);
   ppc_rlwinm(X0, XA, 2, 17, 28);   /* KRPPC_JC_SLOT(pc) * 8 */
   ppc_lis(XF, HA16(tab));
   ppc_add(XF, XF, X0);
   ppc_lwz(X0, XF, LO16(tab));
   ppc_cmplw(X0, XA);
   miss = bc_fwd(BO_FALSE, BI_CR0_EQ);
   ppc_lwz(X0, XF, LO16(tab) + 4);
   ppc_mtctr(X0);
   ppc_bctr();
   patch(miss, J.P);
   if (dni)
   {
      ppc_li(X0, 1);
      ppc_stb(X0, RCTX, OFF_DNI);
   }
   STX(XA, OFF_PC);
   ppc_li(XV, -1);   /* KRPPC_REC_JUMP */
   patch(b_fwd(), stub_exit_ret);
}

static void emit_stubs(void)
{
   int r;

   J.P = 0;
   J.org = 0;
   J.overflow = 0;
   // run(ctx = r3, code = r4)
   TAG(STUB);
   stub_run = J.P;
   ppc_stwu(1, 1, -FRAME);
   MEAS_STUB_FRAME();
   ppc_mflr(X0);
   ppc_stw(X0, 1, FRAME + 4);
   for (r = 26; r <= 31; r++)
      ppc_stw(r, 1, FRAME_SAVE(r));
   ppc_mr(RCTX, XV);
   lis_addr(XF, A(vars));
   ppc_lwz(RHW, XF, 0);
   ppc_lwz(RLW, XF, 4);
   ppc_lwz(RROW, XF, 8);
   LDX(RCYC, OFF_CYC);
   LDX(RBUD, OFF_TGT);
   ppc_mtctr(XA);
   ppc_bctr();
   // exit: everything but the cycle count is in memory; returns 0, or from stub_exit_ret the link record in r3;
   // stub_exit_pc stores r4 to regs.PC first
   stub_exit_pc = J.P;
   STX(XA, OFF_PC);
   stub_exit = J.P;
   ppc_li(XV, 0);
   stub_exit_ret = J.P;
   STX(RCYC, OFF_CYC);
   for (r = 26; r <= 31; r++)
      ppc_lwz(r, 1, FRAME_SAVE(r));
   ppc_lwz(X0, 1, FRAME + 4);
   ppc_mtlr(X0);
   ppc_addi(1, 1, FRAME);
   ppc_blr();
   // call(function = r12, arguments r4, r5): the context goes in r3, the cycle count to memory and back
   stub_call = J.P;
   TAG(CALL);
   ppc_mflr(X0);
   ppc_stw(X0, 1, FRAME_T0);
   STX(RCYC, OFF_CYC);
   ppc_mr(XV, RCTX);
   ppc_mtctr(XF);
   ppc_bctrl();
   LDX(RCYC, OFF_CYC);
   LDX(RBUD, OFF_TGT);
   ppc_lwz(X0, 1, FRAME_T0);
   ppc_mtlr(X0);
   ppc_blr();
   // memory accesses
   TAG(MEM);
   {
      int st, sz;
      for (st = 0; st < 2; st++)
         for (sz = 1; sz <= 4; sz <<= 1)
         {
            stub_mem[st][sz] = J.P;
            emit_mem_stub(sz, st, 1);
            stub_mem_nf[st][sz] = J.P;
            emit_mem_stub(sz, st, 0);
         }
   }
   for (r = 0; r < 4; r++)
      emit_jump_stub(r >> 1, r & 1);
   if (J.P > STUB_WORDS)
      abort();
   cc_commit(0, J.buf, J.P);
   MEAS_MAP_STUBS();
}

/* Blocks discarded by another thread. The SCSP thread runs the SCU DMA that a sound request starts
   (ScuSendSoundRequest -> ScuChekIntrruptDMA(5) -> ScuDmaProc, MSHvSF does it), and its writes into Work RAM
   discard blocks. That thread must not patch the code cache: on the Wii U only the codegen core may switch it
   to RW (another core hangs in OSSwitchSecCodeGenMode, on the console and in Cemu with CEMU_CODEGEN_STRICT=1),
   and the link lists belong to the emulation thread. It queues the block; the emulation thread points the
   jumps into it back at its next dispatch (krppc_drain). */
#define DEFER_N 1024
extern u32 krblk_flush_gen;
static YabMutex *defer_mtx;
static u32 defer_idx[DEFER_N], defer_gen[DEFER_N], defer_n;
static int defer_full;
volatile int krppc_pending;

static void jc_clear(krppc_jc_ent *e)
{
   const int cpu = e >= krppc_jc[1];
   e->pc = ((u32)(e - krppc_jc[cpu]) ^ 1) << 1;   /* a PC of the slot beside it */
}

static void jc_clear_all(void)
{
   u32 i;
   for (i = 0; i < 2 * KRPPC_JC_N; i++)
      jc_clear(&krppc_jc[0][0] + i);
}

/* The entry of t's PC leads to t. Only the emulation thread gives an entry a PC, outside generated code; another thread
   may discard t meanwhile (krppc_discarded): it sets dead, then looks at the entry, as here the other way round, so one
   of the two clears it. */
static void jc_fill(krblk *t)
{
   krppc_jc_ent *e = &krppc_jc[t->cpu][KRPPC_JC_SLOT(t->pc)];

   e->code = (u32)(uintptr_t)t->code;
   e->pc = t->pc;
   __sync_synchronize();
   if (*(volatile u8 *)&t->dead)
      jc_clear(e);
   krppc_stats[KRPPC_ST_JC_FILLS]++;
}

int cc_ready(void)
{
   if (cc_state == 0)
   {
      defer_mtx = YabThreadCreateMutex();
      cc_state = defer_mtx && cc_alloc() == 0 ? 1 : -1;
      if (cc_state == 1)
      {
         emit_stubs();
         jc_clear_all();
         cc_used = STUB_WORDS;
      }
   }
   return cc_state == 1;
}

//////////////////////////////////////////////////////////////////////////////
// Leaving and linking

/* doNotInterrupt = 1 */
void store_dni(void)
{
   const int z = rget(X0);
   ppc_li(z, 1);
   ppc_stb(z, RCTX, OFF_DNI);
   rput(z);
}

void exit_pc(u32 pc, int dni)
{
   const int a = rget(XA);   /* handed to the exit stub */
   li32(a, pc);
   if (dni)
      store_dni();
   jmp_abs(cc_base + stub_exit_pc * 4, 0);
   rput(a);
}

/* call a C function of the context (the handler of an instruction, a test hook); its other arguments, by the
   signature, in XA and XB (held; given back) */
void call_fn(void *fn, int sig)
{
   const u32 args = sig == KRPPC_SIG_CTX ? 0 : sig >= KRPPC_SIG_WR8 ? XBIT(XA) | XBIT(XB) : XBIT(XA);
   const int f = rget(XF);
   li32(f, fn_addr(fn, sig));
   rcall(args | XBIT(f));
   jmp_abs(cc_base + stub_call * 4, 1);
}

/* The block ends and the next PC is pc. The loop test of the interpreter (it passes without looking at the
   cycles when the last instruction set doNotInterrupt: nocheck), then a jump. The jump leads to the block's
   own way back to C, which returns the link record, until krppc_link points it at the code of the block at
   pc; krppc_discarded points it back. */
void end_link(u32 pc, int nocheck)
{
   cold_rec *r;
   int k = -1, site;

   if (!nocheck)
   {
      TAG(TEST);
      ppc_cmplw(RCYC, RBUD);
      r = cold_new(EXIT_PC, bc_fwd(BO_FALSE, BI_CR0_LT));
      r->pc = pc;
   }
   TAG(STUB);
   site = b_fwd();
   if (J.nlink < 2)
   {
      k = J.nlink;
      J.link_site[k] = site;
      J.link_pc[J.nlink++] = pc;
   }
   r = cold_new(EXIT_LINK, site);
   r->pc = pc;
   r->dni = nocheck;
   r->k = k;
}

u32 link_rec(int k)
{
   return k < 0 ? 0 : ((((u32)(J.b - krblk_pool_base(NULL))) << 1) | (u32)k) + 1;
}

//////////////////////////////////////////////////////////////////////////////
// Block compile (branches and the out-of-line code: krppc_branch.c)

u32 FASTCALL krppc_inject_hook(SH2_struct *sh, u32 index);

/* instruction i compiled natively (c cycles): its cycles, core 13's stop test after the first instruction, then the
   link at the block's end or the loop test */
static void block_native_end(const krblk *b, int i, int k, u32 pc, int last, int c)
{
   const u32 dead = A(&b->dead);
   int v, f, z;
   cold_rec *r;

   TAG(BODY);
   ppc_addi(RCYC, RCYC, c);
   TAG(CALL);
   if (krppc_test && i == 0 && !last)
   {
      v = rget(XA);
      li32(v, (u32)(b - krblk_pool_base(NULL)));
      call_fn((void *)krppc_inject_hook, KRPPC_SIG_RD32);
      J.abus_known = 0;
      f = rget(XF);
      z = rget(X0);
      ppc_lis(f, HA16(dead));
      ppc_lbz(z, f, LO16(dead));
      ppc_cmpwi(z, 0);
      rput2(f, z);
      r = cold_new(EXIT_PC, bc_fwd(BO_FALSE, BI_CR0_EQ));
      r->pc = pc + 2;
      r->dni = sets_dni(k);
   }
   if (last)
      end_link(pc + 2, sets_dni(k));
   else if (!sets_dni(k) || J.slow)
   {
      // the loop test; after an instruction that set doNotInterrupt the loop goes on whatever the
      // cycles, but a memory access may have stopped the block (budget register 0): leaving with
      // doNotInterrupt set lets C go on the same way
      TAG(TEST);
      ppc_cmplw(RCYC, RBUD);
      r = cold_new(EXIT_PC, bc_fwd(BO_FALSE, BI_CR0_LT));
      r->pc = pc + 2;
      r->dni = sets_dni(k);
   }
}

/* after a handler that may change PC or discard the block (not a pure kind), before the next instruction */
static void block_handler_tests(const krblk *b, u32 pc)
{
   const u32 dead = A(&b->dead);
   int s1, s2, f, z;
   cold_rec *r;

   // the block goes on only if the handler stepped to the next instruction...
   z = get_x(X0, OFF_PC);
   ppc_xoris(z, z, (pc + 2) >> 16);
   ppc_cmplwi(z, (pc + 2) & 0xFFFF);
   rput(z);
   r = cold_new(EXIT_MEM, bc_fwd(BO_FALSE, BI_CR0_EQ));
   MEAS_CAUSE(r, KRX_PCHG);
   // ...and did not discard this block
   f = rget(XF);
   z = rget(X0);
   ppc_lis(f, HA16(dead));
   ppc_lbz(z, f, LO16(dead));
   ppc_cmpwi(z, 0);
   rput2(f, z);
   r = cold_new(EXIT_MEM, bc_fwd(BO_FALSE, BI_CR0_EQ));
   MEAS_CAUSE(r, KRX_DEAD);
   // the loop test: doNotInterrupt passes (and is cleared), else the cycle count
   TAG(TEST);
   z = rget(X0);
   ppc_lbz(z, RCTX, OFF_DNI);
   ppc_cmpwi(z, 0);
   s1 = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_li(z, 0);
   ppc_stb(z, RCTX, OFF_DNI);
   rput(z);
   s2 = b_fwd();
   patch(s1, J.P);
   ppc_cmplw(RCYC, RBUD);
   cold_new(EXIT_MEM, bc_fwd(BO_FALSE, BI_CR0_LT));
   patch(s2, J.P);
}

/* instruction i left to its handler: the call, then the exit (the last one: returns 1) or the tests */
static int block_handler(const krblk *b, int i, int k, u32 pc, int last)
{
   int v;

   TAG(CALL);
   v = rget(XA);
   li32(v, pc);
   put_x(v, OFF_PC);
   call_fn((void *)b->fn[i], KRPPC_SIG_CTX);
   J.abus_known = 0;
   if (last)
   {
      TAG(STUB);
      MEAS_EXIT(KRX_LASTH);
      jmp_abs(cc_base + stub_exit * 4, 0);
      return 1;
   }
   if (pure_kind(k))
   {
      TAG(TEST);
      ppc_cmplw(RCYC, RBUD);
      cold_new(EXIT_MEM, bc_fwd(BO_FALSE, BI_CR0_LT));
      return 0;
   }
   block_handler_tests(b, pc);
   return 0;
}

static int emit_block(krblk *b)
{
   int i, nat = 0;

   MEAS_START();
   MEAS_ENTRY(b);
   if (krppc_count_loops)
   {
      int rn, ds, cpi = count_loop(b, &rn, &ds);
      if (cpi)
         emit_count_loop(b, rn, cpi, ds);
   }
   J.poll = krppc_poll_loops && poll_loop(b, &J.poll_info);
   if (J.poll)
      emit_poll_entry(b);
   krppc_rc_insn_end();
   for (i = 0; i < b->n; i++)
   {
      const u32 insn = b->insn[i];
      const int k = kind[insn];
      const u32 pc = b->pc + 2 * i;
      const int last = i == b->n - 1;
      int c;

      krppc_rc_insn_end();
      MEAS_INSN(k, i);
      if (last && (krblk_flags[insn] & KRBLK_END) && emit_branch(b, k, insn, pc))
      {
         nat++;
         break;
      }
      c = emit_native(k, insn, pc);
      if (c)
      {
         nat++;
         block_native_end(b, i, k, pc, last, c);
         continue;
      }
      if (block_handler(b, i, k, pc, last))
         break;
   }
   // the exits and slow paths, out of line
   krppc_rc_insn_end();
   MEAS_OUTLINE();
   for (i = 0; i < J.ncold; i++)
   {
      emit_cold(&J.cold[i]);
      krppc_rc_insn_end();
   }
   return nat;
}

//////////////////////////////////////////////////////////////////////////////

int krppc_compile(SH2_struct *sh, krblk *b)
{
   int nat, k;
   u32 *hot;

   (void)sh;
   if (yabsys.usecache || !cc_ready())   /* the cache emulation: memory goes through the cache lines */
      return -1;
   hot = MEAS_HOT(b);
   mem_sync();
   if (cc_used + BUF_WORDS > cc_words)
   {
      krppc_stats[KRPPC_ST_FLUSHES]++;
      return 0;
   }
   J.P = 0;
   J.org = cc_used;
   J.overflow = 0;
   J.ncold = 0;
   J.b = b;
   J.nlink = 0;
   J.pc_mem = 0;
   J.abus_known = 0;
   J.abus_src = -1;
   MEAS_BLOCK(hot);
   mirror_reset();
   krppc_rc_begin();
   nat = emit_block(b);
   krppc_rc_end();
   if (J.overflow)
      return -1;
   cc_commit(cc_used, J.buf, J.P);
   b->code = (void *)(uintptr_t)(cc_base + cc_used * 4);
   b->in_head = 0;
   memset(b->link, 0, sizeof(b->link));
   for (k = 0; k < J.nlink; k++)
   {
      b->link[k][LNK_SITE] = cc_used + J.link_site[k];
      b->link[k][LNK_ORIG] = J.buf[J.link_site[k]];
      b->link[k][LNK_PC] = J.link_pc[k];
   }
   cc_used += J.P;
   krppc_stats[KRPPC_ST_COMPILED]++;
   krppc_stats[KRPPC_ST_INSNS] += b->n;
   krppc_stats[KRPPC_ST_NATIVE] += nat;
   krppc_stats[KRPPC_ST_WORDS] += J.P;
   return 1;
}

int krppc_compile_copy(SH2_struct *sh, krblk *b, u32 *words)
{
   const u32 at = cc_used;
   int r;
   J.copy = 1;
   r = krppc_compile(sh, b);
   J.copy = 0;
   *words = r == 1 ? cc_used - at : 0;
   return r;
}

u32 krppc_run(SH2_struct *sh, krblk *b)
{
   u32 r;
   krppc_stats[KRPPC_ST_ENTERS]++;
   mem_sync();
   krppc_stop = 0;
   MEAS_RUN_BEGIN();
   r = krppc_host_run(sh, b);
   MEAS_RUN_END();
   return r;
}

/* Links. Every block has up to two direct jumps out (link[k]: the word of the jump in the code cache, its
   unlinked instruction, the next record in the list of the target, the target PC). The records that jump to a
   block form a list (in_head, next; a record is (pool index << 1 | k) + 1) so that all of them can be pointed
   back to their own exits when it is discarded. */
#define LNK_LINKED 0x80000000u

static void cc_patch(u32 word, u32 insn)
{
   cc_commit(word, &insn, 1);
}

void krppc_link(u32 rec, krblk *t)
{
   u32 bytes, idx, *L;
   krblk *pool = krblk_pool_base(&bytes), *a;
   s32 off;

   if (!KRPPC_LINK || !rec || cc_state != 1 || !t->code || t->dead)
      return;
   if (rec == KRPPC_REC_JUMP)
   {
      jc_fill(t);
      return;
   }
   idx = (rec - 1) >> 1;
   if (idx >= bytes / sizeof(krblk))
      return;
   a = &pool[idx];
   L = a->link[(rec - 1) & 1];
   if (a->dead || !a->code || a->cpu != t->cpu || !L[LNK_SITE] || (L[LNK_SITE] & LNK_LINKED) || L[LNK_PC] != t->pc)
      return;
   off = (s32)((u32)(uintptr_t)t->code - (cc_base + L[LNK_SITE] * 4));
   cc_patch(L[LNK_SITE], 0x48000000u | ((u32)off & 0x03FFFFFC));
   L[LNK_SITE] |= LNK_LINKED;
   L[LNK_NEXT] = t->in_head;
   L[LNK_TGT] = (u32)(t - pool);
   t->in_head = rec;
   krppc_stats[KRPPC_ST_LINKS]++;
}

static void unlink_into(krblk *b)
{
   u32 rec, *L;
   krblk *pool = krblk_pool_base(NULL);

   for (rec = b->in_head; rec; )
   {
      L = pool[(rec - 1) >> 1].link[(rec - 1) & 1];
      cc_patch(L[LNK_SITE] & ~LNK_LINKED, L[LNK_ORIG]);
      L[LNK_SITE] &= ~LNK_LINKED;
      rec = L[LNK_NEXT];
      L[LNK_NEXT] = 0;
      krppc_stats[KRPPC_ST_UNLINKS]++;
   }
   b->in_head = 0;
}

/* krblk.c, before the pool slot of the discarded block b takes a new block: 0 while jumps into b's code are
   still linked (its unlink waits in the queue of another thread); else b's own linked jumps leave the lists of
   their targets (a record names the slot: it must not stay in a list once the slot is another block's), and 1.
   Their jumps stay as they are: nothing leads into b's code any more (no table entry, no link), so they never
   run. Only on the emulation thread, outside generated code. */
int krppc_reclaim(krblk *b)
{
   krblk *pool = krblk_pool_base(NULL);
   const u32 me = (u32)(b - pool);
   int k;

   if (b->in_head)
      return 0;
   for (k = 0; k < 2; k++)
   {
      u32 *L = b->link[k], *p, rec;
      if (!(L[LNK_SITE] & LNK_LINKED))
         continue;
      rec = ((me << 1) | (u32)k) + 1;
      for (p = &pool[L[LNK_TGT]].in_head; *p; p = &pool[(*p - 1) >> 1].link[(*p - 1) & 1][LNK_NEXT])
         if (*p == rec)
         {
            *p = L[LNK_NEXT];
            break;
         }
      L[LNK_SITE] &= ~LNK_LINKED;
      L[LNK_NEXT] = 0;
   }
   return 1;
}

void krppc_discarded(krblk *b)
{
   krppc_jc_ent *e = &krppc_jc[b->cpu][KRPPC_JC_SLOT(b->pc)];

   if (cc_state != 1)
      return;
   __sync_synchronize();   /* b->dead first (jc_fill) */
   if (e->pc == b->pc)
   {
      jc_clear(e);
      krppc_stats[KRPPC_ST_JC_CLEARS]++;
   }
   krppc_stop = 1;
   if (!other_thread())
   {
      unlink_into(b);
      return;
   }
   YabThreadLock(defer_mtx);
   if (defer_n < DEFER_N)
   {
      defer_idx[defer_n] = (u32)(b - krblk_pool_base(NULL));
      defer_gen[defer_n++] = krblk_flush_gen;
   }
   else
      defer_full = 1;
   krppc_pending = 1;
   krppc_stats[KRPPC_ST_DEFERRED]++;
   YabThreadUnLock(defer_mtx);
}

int krppc_drain(void)
{
   static u32 idx[DEFER_N], gen[DEFER_N];
   u32 n, i;
   int full;
   krblk *pool = krblk_pool_base(NULL);

   YabThreadLock(defer_mtx);
   n = defer_n;
   full = defer_full;
   memcpy(idx, defer_idx, n * sizeof(u32));
   memcpy(gen, defer_gen, n * sizeof(u32));
   defer_n = 0;
   defer_full = 0;
   krppc_pending = 0;
   YabThreadUnLock(defer_mtx);
   if (full)
      return 1;
   for (i = 0; i < n; i++)
      if (gen[i] == krblk_flush_gen)   /* else the code cache was emptied since */
         unlink_into(&pool[idx[i]]);
   return 0;
}

/* core 13: generated code calls this after the first instruction of a block; now and then it discards the
   block, as a store into it would */
u32 FASTCALL krppc_inject_hook(SH2_struct *sh, u32 index)
{
   static u32 inject;
   krblk *b = krblk_pool_base(NULL) + index;

   (void)sh;
   if (!b->dead && ++inject % 61 == 0)
      krblk_discard(b);
   return 0;
}

u32 krppc_cc_gen;

void krppc_reset(void)
{
   krppc_cc_gen++;
   if (cc_state == 1)
   {
#ifdef KRPPC_SIM
      krppc_probe_fold();
#endif
      cc_used = STUB_WORDS;
      jc_clear_all();
      MEAS_MAP_RESET();
      YabThreadLock(defer_mtx);
      defer_n = 0;
      defer_full = 0;
      krppc_pending = 0;
      YabThreadUnLock(defer_mtx);
   }
}

void krppc_init(void)
{
   krppc_kinds_init(kind);
   krppc_active = SH2Core->id == SH2CORE_KRONOS_PPC || SH2Core->id == SH2CORE_KRONOS_PPC_TEST;
   krppc_test = SH2Core->id == SH2CORE_KRONOS_PPC_TEST;
   memset(krppc_stats, 0, sizeof(krppc_stats));
   krppc_reset();
}
