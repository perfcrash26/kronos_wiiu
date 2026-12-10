/*  Wii U port of Kronos: the kind of every SH-2 instruction word, for the recompiler (krppc.c).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later). Kronos's handlers are generated per
    instruction word (sh2_functions.inc), so the kind cannot be read off the handler as our Yabause port did;
    this is the SH-2 decoder of the programming manual. It must give, for every word, the handler Kronos's
    table has (SH2undecoded where Kronos has none): checked by wiiu/tools/krppc-kind-check.sh, which builds
    this file with KRPPC_KIND_TEST and compares with sh2_functions.inc.
*/

#ifdef KRPPC_KIND_TEST
#include <stdio.h>
typedef unsigned char u8;
#else
#include "core.h"
#endif
#include "krppc_kind.h"

const char *const krppc_kind_name[KRK_COUNT] = {
   "undecoded",
#define KRPPC_X(n) #n,
   KRPPC_OPS(KRPPC_X)
#undef KRPPC_X
};

static int decode(unsigned i)
{
   const unsigned n = (i >> 8) & 15, lo4 = i & 15, lo8 = i & 0xFF;
   (void)n;
   switch (i >> 12)
   {
   case 0x0:
      switch (lo4)
      {
      case 0x2: return lo8 == 0x02 ? KRK_stcsr : lo8 == 0x12 ? KRK_stcgbr : lo8 == 0x22 ? KRK_stcvbr : KRK_undecoded;
      case 0x3: return lo8 == 0x03 ? KRK_bsrf : lo8 == 0x23 ? KRK_braf : KRK_undecoded;
      case 0x4: return KRK_movbs0;
      case 0x5: return KRK_movws0;
      case 0x6: return KRK_movls0;
      case 0x7: return KRK_mull;
      case 0x8: return i == 0x0008 ? KRK_clrt : i == 0x0018 ? KRK_sett : i == 0x0028 ? KRK_clrmac : KRK_undecoded;
      case 0x9: return i == 0x0009 ? KRK_nop : i == 0x0019 ? KRK_div0u : lo8 == 0x29 ? KRK_movt : KRK_undecoded;
      case 0xA: return lo8 == 0x0A ? KRK_stsmach : lo8 == 0x1A ? KRK_stsmacl : lo8 == 0x2A ? KRK_stspr : KRK_undecoded;
      case 0xB: return i == 0x000B ? KRK_rts : i == 0x001B ? KRK_sleep : i == 0x002B ? KRK_rte : KRK_undecoded;
      case 0xC: return KRK_movbl0;
      case 0xD: return KRK_movwl0;
      case 0xE: return KRK_movll0;
      case 0xF: return KRK_macl;
      }
      return KRK_undecoded;
   case 0x1: return KRK_movls4;
   case 0x2:
   {
      static const unsigned char k[16] = { KRK_movbs, KRK_movws, KRK_movls, KRK_undecoded, KRK_movbm, KRK_movwm,
         KRK_movlm, KRK_div0s, KRK_tst, KRK_y_and, KRK_y_xor, KRK_y_or, KRK_cmpstr, KRK_xtrct, KRK_mulu, KRK_muls };
      return k[lo4];
   }
   case 0x3:
   {
      static const unsigned char k[16] = { KRK_cmpeq, KRK_undecoded, KRK_cmphs, KRK_cmpge, KRK_div1, KRK_dmulu,
         KRK_cmphi, KRK_cmpgt, KRK_sub, KRK_undecoded, KRK_subc, KRK_subv, KRK_add, KRK_dmuls, KRK_addc, KRK_addv };
      return k[lo4];
   }
   case 0x4:
      if (lo4 == 0xF)
         return KRK_macw;
      switch (lo8)
      {
      case 0x00: return KRK_shll;     case 0x01: return KRK_shlr;     case 0x02: return KRK_stsmmach;
      case 0x03: return KRK_stcmsr;   case 0x04: return KRK_rotl;     case 0x05: return KRK_rotr;
      case 0x06: return KRK_ldsmmach; case 0x07: return KRK_ldcmsr;   case 0x08: return KRK_shll2;
      case 0x09: return KRK_shlr2;    case 0x0A: return KRK_ldsmach;  case 0x0B: return KRK_jsr;
      case 0x0E: return KRK_ldcsr;
      case 0x10: return KRK_dt;       case 0x11: return KRK_cmppz;    case 0x12: return KRK_stsmmacl;
      case 0x13: return KRK_stcmgbr;  case 0x15: return KRK_cmppl;    case 0x16: return KRK_ldsmmacl;
      case 0x17: return KRK_ldcmgbr;  case 0x18: return KRK_shll8;    case 0x19: return KRK_shlr8;
      case 0x1A: return KRK_ldsmacl;  case 0x1B: return KRK_tas;      case 0x1E: return KRK_ldcgbr;
      case 0x20: return KRK_shal;     case 0x21: return KRK_shar;     case 0x22: return KRK_stsmpr;
      case 0x23: return KRK_stcmvbr;  case 0x24: return KRK_rotcl;    case 0x25: return KRK_rotcr;
      case 0x26: return KRK_ldsmpr;   case 0x27: return KRK_ldcmvbr;  case 0x28: return KRK_shll16;
      case 0x29: return KRK_shlr16;   case 0x2A: return KRK_ldspr;    case 0x2B: return KRK_jmp;
      case 0x2E: return KRK_ldcvbr;
      }
      return KRK_undecoded;
   case 0x5: return KRK_movll4;
   case 0x6:
   {
      static const unsigned char k[16] = { KRK_movbl, KRK_movwl, KRK_movll, KRK_mov, KRK_movbp, KRK_movwp, KRK_movlp,
         KRK_y_not, KRK_swapb, KRK_swapw, KRK_negc, KRK_neg, KRK_extub, KRK_extuw, KRK_extsb, KRK_extsw };
      return k[lo4];
   }
   case 0x7: return KRK_addi;
   case 0x8:
      switch (n)
      {
      case 0x0: return KRK_movbs4; case 0x1: return KRK_movws4; case 0x4: return KRK_movbl4; case 0x5: return KRK_movwl4;
      case 0x8: return KRK_cmpim;  case 0x9: return KRK_bt;     case 0xB: return KRK_bf;     case 0xD: return KRK_bts;
      case 0xF: return KRK_bfs;
      }
      return KRK_undecoded;
   case 0x9: return KRK_movwi;
   case 0xA: return KRK_bra;
   case 0xB: return KRK_bsr;
   case 0xC:
   {
      static const unsigned char k[16] = { KRK_movbsg, KRK_movwsg, KRK_movlsg, KRK_trapa, KRK_movblg, KRK_movwlg,
         KRK_movllg, KRK_mova, KRK_tsti, KRK_andi, KRK_xori, KRK_ori, KRK_tstm, KRK_andm, KRK_xorm, KRK_orm };
      return k[n];
   }
   case 0xD: return KRK_movli;
   case 0xE: return KRK_movi;
   }
   return KRK_undecoded;
}

void krppc_kinds_init(u8 *kind)
{
   unsigned i;
   for (i = 0; i < 0x10000; i++)
      kind[i] = (u8)decode(i);
}

#ifdef KRPPC_KIND_TEST
/* one line per word: the Kronos handler name it must have (y_and -> and) */
int main(void)
{
   static u8 k[0x10000];
   unsigned i;
   krppc_kinds_init(k);
   for (i = 0; i < 0x10000; i++)
   {
      const char *s = krppc_kind_name[k[i]];
      if (s[0] == 'y' && s[1] == '_')
         s += 2;
      printf("%04x SH2%s\n", i, s);
   }
   return 0;
}
#endif
