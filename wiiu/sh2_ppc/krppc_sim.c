/*  Wii U port of Kronos: a simulator for the PowerPC code of the SH-2 recompiler (krppc.c) on hosts that are
    not PowerPC, so that the generated code can be checked bit for bit against the interpreter on x86.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later). It is the simulator of our Yabause Wii U
    port (sh2_ppc/sh2ppc_sim.c there) with Kronos's calling conventions: C functions are called with the
    context and up to two more arguments, and there are tens of thousands of instruction handlers.

    It knows the instructions krppc.c emits and nothing else: an unknown instruction stops the program, so an
    instruction the code generator was not meant to use is found at once. Addresses in the simulated code are
    made-up 32-bit ones; a region table says which host memory they stand for and how it is laid out (the
    emulator's memory arrays keep their host byte order, so "big-endian RAM" goes through the T2 accessors).
*/

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "krppc.h"
#include "krprobe.h"

#ifdef KRPPC_SIM

#define MAX_REGIONS 32   /* krprof_gi, krhot_cnt (krhot.h), the replay copies (krreplay.h), F4L's three */
#define MAX_FNS 0x20000
#define FN_HASH 0x40000

static krppc_region regions[MAX_REGIONS];
static int n_regions;
static struct { void *fn; int sig; } fns[MAX_FNS];
static int n_fns;
static int fn_hash[FN_HASH];   /* index + 1 */

static u32 R[32], CR, LR, CTR, CA;

u64 krppc_sim_count[4];   /* executed: host instructions, -, calls of C functions, runs from C */
const u8 *krppc_sim_tags;  /* one per word of the code region */
u64 krppc_sim_cat[8];      /* executed instructions per tag */
u64 krppc_sim_calls[8];    /* calls of C per signature */
u32 *krppc_sim_wcount, *krppc_sim_wstub, *krppc_sim_wcall;   /* event counters (krppc.h) */
const u32 *krppc_sim_owner;
u32 krppc_sim_words;
u64 krppc_sim_mem[2][2];
static u32 last_w;   /* the block word run last (stub instructions and calls are put on it) */

static void sim_die(const char *what, u32 pc, u32 v)
{
   fprintf(stderr, "[krppc sim] %s (pc %08X, %08X)\n", what, (unsigned)pc, (unsigned)v);
   abort();
}

void krppc_sim_region(u32 base, u32 size, void *host, int kind)
{
   int i;

   for (i = 0; i < n_regions; i++)
      if (regions[i].base == base)
         break;
   if (i == MAX_REGIONS)
      sim_die("too many regions", 0, base);
   if (i == n_regions)
      n_regions++;
   regions[i].base = base;
   regions[i].size = size;
   regions[i].host = host;
   regions[i].kind = kind;
}

u32 krppc_sim_addr(const void *host)
{
   int i;

   for (i = 0; i < n_regions; i++)
   {
      const krppc_region *r = &regions[i];
      if ((const u8 *)host >= (const u8 *)r->host && (const u8 *)host < (const u8 *)r->host + r->size)
         return r->base + (u32)((const u8 *)host - (const u8 *)r->host);
   }
   sim_die("host address outside every region", 0, (u32)(uintptr_t)host);
   return 0;
}

u32 krppc_sim_fn(void *fn, int sig)
{
   u32 h = (u32)(((uintptr_t)fn >> 2) * 2654435761u) & (FN_HASH - 1);

   while (fn_hash[h])
   {
      if (fns[fn_hash[h] - 1].fn == fn)
         return KRPPC_SIM_FN_BASE + (fn_hash[h] - 1) * 16;
      h = (h + 1) & (FN_HASH - 1);
   }
   if (n_fns == MAX_FNS)
      sim_die("too many functions", 0, 0);
   fns[n_fns].fn = fn;
   fns[n_fns].sig = sig;
   fn_hash[h] = ++n_fns;
   return KRPPC_SIM_FN_BASE + (n_fns - 1) * 16;
}

/* the registered functions (a function's address in generated code is KRPPC_SIM_FN_BASE + 16 * its index) */
int krppc_sim_fn_count(void)
{
   return n_fns;
}

/* forget the functions registered after the first n (newest first: with linear probing, an older entry's chain
   never runs through a newer one's slot); the next registrations get those indices again. For a test that wants
   addresses independent of what ran before it (H13); no code that uses them may stay. */
void krppc_sim_fn_truncate(int n)
{
   while (n_fns > n && n_fns > 0)
   {
      void *fn = fns[n_fns - 1].fn;
      u32 h = (u32)(((uintptr_t)fn >> 2) * 2654435761u) & (FN_HASH - 1);
      while (fn_hash[h] != n_fns)
         h = (h + 1) & (FN_HASH - 1);
      fn_hash[h] = 0;
      n_fns--;
   }
}

static const krppc_region *find(u32 ea, u32 pc)
{
   static const krppc_region *last;
   int i;

   if (last && ea - last->base < last->size)
      return last;
   for (i = 0; i < n_regions; i++)
      if (ea - regions[i].base < regions[i].size)
         return last = &regions[i];
   sim_die("access outside every region", pc, ea);
   return NULL;
}

static void *host_of(u32 ea, u32 pc)
{
   const krppc_region *r = find(ea, pc);
   return (u8 *)r->host + (ea - r->base);
}

static u32 load(u32 ea, int size, u32 pc)
{
   const krppc_region *r = find(ea, pc);
   const u32 off = ea - r->base;
   u8 *p = (u8 *)r->host + off;

   switch (r->kind)
   {
      case KRPPC_SIMR_CTX:
      case KRPPC_SIMR_STACK:
      case KRPPC_SIMR_WORDS:
         if (size == 4)
         {
            if (off & 3)
               sim_die("unaligned word load", pc, ea);
            return *(u32 *)p;
         }
         if (size == 2)
            return *(u16 *)p;
         return *p;
      case KRPPC_SIMR_T2:
         if (UNLIKELY(krp_on))
            krppc_sim_mem[r->host == HighWram ? 0 : 1][0]++;
         if (size == 4)
            return T2ReadLong((u8 *)r->host, off);
         if (size == 2)
            return T2ReadWord((u8 *)r->host, off);
         return T2ReadByte((u8 *)r->host, off);
      case KRPPC_SIMR_BYTES:
         if (size != 1)
            sim_die("wide load from a byte region", pc, ea);
         return *p;
   }
   sim_die("load from a region that has no data", pc, ea);
   return 0;
}

static void store(u32 ea, int size, u32 v, u32 pc)
{
   const krppc_region *r = find(ea, pc);
   const u32 off = ea - r->base;
   u8 *p = (u8 *)r->host + off;

   switch (r->kind)
   {
      case KRPPC_SIMR_CTX:
      case KRPPC_SIMR_STACK:
      case KRPPC_SIMR_WORDS:
      case KRPPC_SIMR_BYTES:
         if (size == 4)
            *(u32 *)p = v;
         else if (size == 2)
            *(u16 *)p = (u16)v;
         else
            *p = (u8)v;
         return;
      case KRPPC_SIMR_T2:
         if (UNLIKELY(krp_on))
            krppc_sim_mem[r->host == HighWram ? 0 : 1][1]++;
         if (size == 4)
            T2WriteLong((u8 *)r->host, off, v);
         else if (size == 2)
            T2WriteWord((u8 *)r->host, off, (u16)v);
         else
            T2WriteByte((u8 *)r->host, off, (u8)v);
         return;
   }
   sim_die("store to a read-only region", pc, ea);
}

static void host_call(u32 pc)
{
   const u32 idx = (pc - KRPPC_SIM_FN_BASE) / 16;
   u32 ret = 0xDEAD0003;
   SH2_struct *sh;
   int i;

   if (idx >= (u32)n_fns || ((pc - KRPPC_SIM_FN_BASE) & 15))
      sim_die("call of an unknown function", pc, 0);
   sh = (SH2_struct *)host_of(R[3], pc);
   krppc_sim_calls[fns[idx].sig & 7]++;
   if (UNLIKELY(krp_on) && krppc_sim_wcall && last_w)
      krppc_sim_wcall[last_w]++;
   switch (fns[idx].sig)
   {
      case KRPPC_SIG_CTX: ((void (FASTCALL *)(SH2_struct *))fns[idx].fn)(sh); break;
      case KRPPC_SIG_RD8: ret = ((u8 (FASTCALL *)(SH2_struct *, u32))fns[idx].fn)(sh, R[4]); break;
      case KRPPC_SIG_RD16: ret = ((u16 (FASTCALL *)(SH2_struct *, u32))fns[idx].fn)(sh, R[4]); break;
      case KRPPC_SIG_RD32: ret = ((u32 (FASTCALL *)(SH2_struct *, u32))fns[idx].fn)(sh, R[4]); break;
      case KRPPC_SIG_WR8: ((void (FASTCALL *)(SH2_struct *, u32, u8))fns[idx].fn)(sh, R[4], (u8)R[5]); break;
      case KRPPC_SIG_WR16: ((void (FASTCALL *)(SH2_struct *, u32, u16))fns[idx].fn)(sh, R[4], (u16)R[5]); break;
      case KRPPC_SIG_WR32: ((void (FASTCALL *)(SH2_struct *, u32, u32))fns[idx].fn)(sh, R[4], R[5]); break;
      default: sim_die("bad function signature", pc, fns[idx].sig);
   }
   // what a C function may destroy is destroyed
   R[0] = 0xDEAD0000;
   R[3] = ret;
   for (i = 4; i <= 12; i++)
      R[i] = 0xDEAD0000 + i;
   CTR = 0xDEAD00C7;
   CA = 1;
   CR = (CR & 0x00FFF000) | 0x5A000A5A;   // cr0, cr1, cr5-cr7; cr2-cr4 are kept by callees
}

static INLINE u32 mask(int mb, int me)
{
   const u32 a = 0xFFFFFFFFu >> mb, b = 0xFFFFFFFFu << (31 - me);
   return mb <= me ? (a & b) : (a | b);
}

static INLINE u32 rotl(u32 v, int n)
{
   return n ? (v << n) | (v >> (32 - n)) : v;
}

static INLINE void set_cr(int crf, u32 bits)
{
   const int sh = (7 - crf) * 4;
   CR = (CR & ~(0xFu << sh)) | (bits << sh);
}

static INLINE void cr0_of(u32 v)
{
   set_cr(0, (s32)v < 0 ? 8 : v ? 4 : 2);
}

u32 krppc_sim_run(u32 pc, u32 r3, u32 r4, u32 r5)
{
   const krppc_region *code = NULL;
   int i;

   for (i = 0; i < n_regions; i++)
      if (regions[i].kind == KRPPC_SIMR_CODE)
         code = &regions[i];
   for (i = 0; i < n_regions; i++)
      if (regions[i].kind == KRPPC_SIMR_STACK)
         R[1] = regions[i].base + regions[i].size - 64;
   if (!code)
      sim_die("no code region", pc, 0);
   R[3] = r3;
   R[4] = r4;
   R[5] = r5;
   LR = KRPPC_SIM_MAGIC_LR;
   krppc_sim_count[3]++;
   last_w = 0;
   if (UNLIKELY(krp_on) && !krppc_sim_wcount && krppc_sim_words)
   {
      krppc_sim_wcount = (u32 *)calloc(krppc_sim_words, sizeof(u32));
      krppc_sim_wstub = (u32 *)calloc(krppc_sim_words, sizeof(u32));
      krppc_sim_wcall = (u32 *)calloc(krppc_sim_words, sizeof(u32));
   }

   for (;;)
   {
      u32 insn, a, b, v;
      int rd, ra, rb, rc;
      s32 simm;
      u32 uimm;

      if (pc == KRPPC_SIM_MAGIC_LR)
         return R[3];
      if (pc >= KRPPC_SIM_FN_BASE && pc < KRPPC_SIM_FN_BASE + 0x10000000u)
      {
         krppc_sim_count[2]++;
         host_call(pc);
         pc = LR;
         continue;
      }
      if (pc - code->base >= code->size || (pc & 3))
         sim_die("execution outside the code cache", pc, 0);
      insn = ((u32 *)code->host)[(pc - code->base) >> 2];
      krppc_sim_count[0]++;
      if (krppc_sim_tags)
         krppc_sim_cat[krppc_sim_tags[(pc - code->base) >> 2] & 7]++;
      if (UNLIKELY(krp_on) && krppc_sim_wcount)
      {
         const u32 w = (pc - code->base) >> 2;
         if (krppc_sim_owner[w])
         {
            krppc_sim_wcount[w]++;
            last_w = w;
         }
         else if (last_w)
            krppc_sim_wstub[last_w]++;
      }
      rd = (insn >> 21) & 31;
      ra = (insn >> 16) & 31;
      rb = (insn >> 11) & 31;
      rc = insn & 1;
      simm = (s32)(s16)insn;
      uimm = insn & 0xFFFF;
      pc += 4;

      switch (insn >> 26)
      {
         case 10:   // cmpli
            a = R[ra];
            set_cr(rd >> 2, a < uimm ? 8 : a > uimm ? 4 : 2);
            break;
         case 11:   // cmpi
            set_cr(rd >> 2, (s32)R[ra] < simm ? 8 : (s32)R[ra] > simm ? 4 : 2);
            break;
         case 12:   // addic
            a = R[ra];
            R[rd] = a + (u32)simm;
            CA = R[rd] < a;
            break;
         case 14:   // addi
            R[rd] = (ra ? R[ra] : 0) + (u32)simm;
            break;
         case 15:   // addis
            R[rd] = (ra ? R[ra] : 0) + ((u32)simm << 16);
            break;
         case 16:   // bc
         {
            const int bo = rd, bi = ra;
            int ok;
            if (!(bo & 4))
               sim_die("bc with the count register", pc - 4, insn);
            ok = (bo & 16) || (int)((CR >> (31 - bi)) & 1) == ((bo >> 3) & 1);
            if (insn & 2)
               sim_die("absolute bc", pc - 4, insn);
            if (rc)
               LR = pc;
            if (ok)
               pc = pc - 4 + (u32)(s32)(s16)(insn & 0xFFFC);
            break;
         }
         case 18:   // b
         {
            s32 li = insn & 0x03FFFFFC;
            if (li & 0x02000000)
               li |= 0xFC000000;
            if (insn & 2)
               sim_die("absolute b", pc - 4, insn);
            if (rc)
               LR = pc;
            pc = pc - 4 + (u32)li;
            break;
         }
         case 19:
            switch ((insn >> 1) & 0x3FF)
            {
               case 33: case 129: case 193: case 225:   // crnor, crandc, crxor, crnand
               case 257: case 289: case 417: case 449:  // crand, creqv, crorc, cror
               {
                  const u32 x = (CR >> (31 - ra)) & 1, y = (CR >> (31 - rb)) & 1;
                  const int xo = (insn >> 1) & 0x3FF;
                  const u32 z = xo == 33 ? !(x | y) : xo == 129 ? x & !y : xo == 193 ? x ^ y : xo == 225 ? !(x & y) :
                                xo == 257 ? x & y : xo == 289 ? !(x ^ y) : xo == 417 ? x | !y : x | y;
                  CR = (CR & ~(0x80000000u >> rd)) | (z << (31 - rd));
                  break;
               }
               case 0:     // mcrf
                  set_cr(rd >> 2, (CR >> (28 - (ra & 0x1C))) & 15);
                  break;
               case 16:    // bclr
                  if ((rd & 0x14) != 0x14)
                     sim_die("conditional bclr", pc - 4, insn);
                  a = LR;
                  if (rc)
                     LR = pc;
                  pc = a & ~3u;
                  break;
               case 528:   // bcctr
                  if ((rd & 0x14) != 0x14)
                     sim_die("conditional bcctr", pc - 4, insn);
                  if (rc)
                     LR = pc;
                  pc = CTR & ~3u;
                  break;
               default:
                  sim_die("unknown instruction (19)", pc - 4, insn);
            }
            break;
         case 20:   // rlwimi
            v = mask((insn >> 6) & 31, (insn >> 1) & 31);
            R[ra] = (rotl(R[rd], rb) & v) | (R[ra] & ~v);
            if (rc)
               cr0_of(R[ra]);
            break;
         case 21:   // rlwinm
            R[ra] = rotl(R[rd], rb) & mask((insn >> 6) & 31, (insn >> 1) & 31);
            if (rc)
               cr0_of(R[ra]);
            break;
         case 24: R[ra] = R[rd] | uimm; break;            // ori
         case 25: R[ra] = R[rd] | (uimm << 16); break;    // oris
         case 26: R[ra] = R[rd] ^ uimm; break;            // xori
         case 27: R[ra] = R[rd] ^ (uimm << 16); break;    // xoris
         case 28: R[ra] = R[rd] & uimm; cr0_of(R[ra]); break;            // andi.
         case 29: R[ra] = R[rd] & (uimm << 16); cr0_of(R[ra]); break;    // andis.
         case 31:
         {
            const int xo = (insn >> 1) & 0x3FF;
            a = R[ra];
            b = R[rb];
            switch (xo)
            {
               case 0:     // cmp
                  set_cr(rd >> 2, (s32)a < (s32)b ? 8 : (s32)a > (s32)b ? 4 : 2);
                  break;
               case 32:    // cmpl
                  set_cr(rd >> 2, a < b ? 8 : a > b ? 4 : 2);
                  break;
               case 19:    // mfcr
                  R[rd] = CR;
                  break;
               case 144:   // mtcrf
               {
                  const u32 fxm = (insn >> 12) & 0xFF;
                  u32 m = 0;
                  int f;
                  for (f = 0; f < 8; f++)
                     if (fxm & (0x80 >> f))
                        m |= 0xF0000000u >> (f * 4);
                  CR = (CR & ~m) | (R[rd] & m);
                  break;
               }
               case 339:   // mfspr
               case 467:   // mtspr
               {
                  const int spr = ((insn >> 16) & 31) | (((insn >> 11) & 31) << 5);
                  u32 *p = spr == 8 ? &LR : spr == 9 ? &CTR : NULL;
                  if (!p)
                     sim_die("unknown SPR", pc - 4, insn);
                  if (xo == 339)
                     R[rd] = *p;
                  else
                     *p = R[rd];
                  break;
               }
               case 23:  R[rd] = load((ra ? a : 0) + b, 4, pc - 4); break;                    // lwzx
               case 87:  R[rd] = load((ra ? a : 0) + b, 1, pc - 4); break;                    // lbzx
               case 279: R[rd] = load((ra ? a : 0) + b, 2, pc - 4); break;                    // lhzx
               case 343: R[rd] = (u32)(s32)(s16)load((ra ? a : 0) + b, 2, pc - 4); break;     // lhax
               case 151: store((ra ? a : 0) + b, 4, R[rd], pc - 4); break;                    // stwx
               case 215: store((ra ? a : 0) + b, 1, R[rd], pc - 4); break;                    // stbx
               case 407: store((ra ? a : 0) + b, 2, R[rd], pc - 4); break;                    // sthx
               // logical: the source is in the "rd" field, the destination in "ra"
               case 28:  v = R[rd] & b; goto logical;       // and
               case 60:  v = R[rd] & ~b; goto logical;      // andc
               case 444: v = R[rd] | b; goto logical;       // or
               case 316: v = R[rd] ^ b; goto logical;       // xor
               case 124: v = ~(R[rd] | b); goto logical;    // nor
               case 954: v = (u32)(s32)(s8)R[rd]; goto logical;    // extsb
               case 922: v = (u32)(s32)(s16)R[rd]; goto logical;   // extsh
               case 26:    // cntlzw
                  v = 0;
                  while (v < 32 && !(R[rd] & (0x80000000u >> v)))
                     v++;
                  goto logical;
               case 824:   // srawi
                  v = (u32)((s32)R[rd] >> rb);
                  CA = (s32)R[rd] < 0 && rb && (R[rd] & ((1u << rb) - 1));
               logical:
                  R[ra] = v;
                  if (rc)
                     cr0_of(v);
                  break;
               default:
                  if (insn & 0x400)
                     sim_die("arithmetic with OE", pc - 4, insn);
                  switch (xo & 0x1FF)
                  {
                     case 266: v = a + b; break;                                   // add
                     case 40:  v = b - a; break;                                   // subf
                     case 104: v = 0 - a; break;                                   // neg
                     case 235: v = a * b; break;                                   // mullw
                     case 75:  v = (u32)(((s64)(s32)a * (s64)(s32)b) >> 32); break;   // mulhw
                     case 11:  v = (u32)(((u64)a * (u64)b) >> 32); break;           // mulhwu
                     case 459: v = b ? a / b : 0; break;                           // divwu
                     case 10:  v = a + b; CA = v < a; break;                        // addc
                     case 138:                                                      // adde
                     {
                        const u64 t = (u64)a + b + CA;
                        v = (u32)t;
                        CA = (u32)(t >> 32);
                        break;
                     }
                     default:
                        sim_die("unknown instruction (31)", pc - 4, insn);
                        v = 0;
                  }
                  R[rd] = v;
                  if (rc)
                     cr0_of(v);
            }
            break;
         }
         case 32: R[rd] = load((ra ? R[ra] : 0) + (u32)simm, 4, pc - 4); break;                  // lwz
         case 34: R[rd] = load((ra ? R[ra] : 0) + (u32)simm, 1, pc - 4); break;                  // lbz
         case 40: R[rd] = load((ra ? R[ra] : 0) + (u32)simm, 2, pc - 4); break;                  // lhz
         case 42: R[rd] = (u32)(s32)(s16)load((ra ? R[ra] : 0) + (u32)simm, 2, pc - 4); break;   // lha
         case 36: store((ra ? R[ra] : 0) + (u32)simm, 4, R[rd], pc - 4); break;                  // stw
         case 38: store((ra ? R[ra] : 0) + (u32)simm, 1, R[rd], pc - 4); break;                  // stb
         case 44: store((ra ? R[ra] : 0) + (u32)simm, 2, R[rd], pc - 4); break;                  // sth
         case 37:   // stwu
            a = R[ra] + (u32)simm;
            store(a, 4, R[rd], pc - 4);
            R[ra] = a;
            break;
         default:
            sim_die("unknown instruction", pc - 4, insn);
      }
   }
}

#endif
