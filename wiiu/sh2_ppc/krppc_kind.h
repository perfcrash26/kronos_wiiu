/*  Wii U port of Kronos: SH-2 instruction kinds for the recompiler (krppc.c, krppc_kind.c).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later). The list is the one of our Yabause Wii U
    port (sh2_ppc/sh2ppc.h there): the names of the interpreter's handlers, y_ in front of C keywords.
*/
#ifndef KRPPC_KIND_H
#define KRPPC_KIND_H

#define KRPPC_OPS(X) \
   X(add) X(addi) X(addc) X(addv) X(y_and) X(andi) X(andm) X(bf) X(bfs) X(bra) X(braf) X(bsr) \
   X(bsrf) X(bt) X(bts) X(clrmac) X(clrt) X(cmpeq) X(cmpge) X(cmpgt) X(cmphi) X(cmphs) X(cmpim) X(cmppl) \
   X(cmppz) X(cmpstr) X(div0s) X(div0u) X(div1) X(dmuls) X(dmulu) X(dt) X(extsb) X(extsw) X(extub) X(extuw) \
   X(jmp) X(jsr) X(ldcgbr) X(ldcmgbr) X(ldcmsr) X(ldcmvbr) X(ldcsr) X(ldcvbr) X(ldsmach) X(ldsmacl) \
   X(ldsmmach) X(ldsmmacl) X(ldsmpr) X(ldspr) X(macl) X(macw) X(mov) X(mova) X(movbl) X(movbl0) X(movbl4) \
   X(movblg) X(movbm) X(movbp) X(movbs) X(movbs0) X(movbs4) X(movbsg) X(movi) X(movli) X(movll) X(movll0) \
   X(movll4) X(movllg) X(movlm) X(movlp) X(movls) X(movls0) X(movls4) X(movlsg) X(movt) X(movwi) X(movwl) \
   X(movwl0) X(movwl4) X(movwlg) X(movwm) X(movwp) X(movws) X(movws0) X(movws4) X(movwsg) X(mull) X(muls) \
   X(mulu) X(neg) X(negc) X(nop) X(y_not) X(y_or) X(ori) X(orm) X(rotcl) X(rotcr) X(rotl) X(rotr) X(rte) \
   X(rts) X(sett) X(shal) X(shar) X(shll) X(shll2) X(shll8) X(shll16) X(shlr) X(shlr2) X(shlr8) X(shlr16) \
   X(stcgbr) X(stcmgbr) X(stcmsr) X(stcmvbr) X(stcsr) X(stcvbr) X(stsmach) X(stsmacl) X(stsmmach) \
   X(stsmmacl) X(stsmpr) X(stspr) X(sub) X(subc) X(subv) X(swapb) X(swapw) X(tas) X(trapa) X(tst) X(tsti) \
   X(tstm) X(y_xor) X(xori) X(xorm) X(xtrct) X(sleep)

enum
{
   KRK_undecoded = 0,
#define KRPPC_X(n) KRK_##n,
   KRPPC_OPS(KRPPC_X)
#undef KRPPC_X
   KRK_COUNT
};

extern const char *const krppc_kind_name[KRK_COUNT];
void krppc_kinds_init(u8 *kind);

#endif
