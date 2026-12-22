/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu: facts about SH-2 instruction words the cases need: the decoder's kind (krppc_kind.c), block ends and delay
 * slots (krblk_flags), the registers a word uses as memory addresses, and random states that keep those addresses in
 * the test windows (krppcu.h). */
#include <string.h>
#include "krppcu.h"
#include "krppc_kind.h"
#include "memory.h"

u8 krppcu_kind[0x10000];

int krppcu_has_delay(u16 w)
{
	return (krblk_flags[w] & KRBLK_DELAY) != 0;
}

int krppcu_block_end(u16 w)
{
	return (krblk_flags[w] & KRBLK_END) != 0;
}

int krppcu_addr_roles(u16 w, unsigned *base, unsigned *index, int *gbr, int *stack)
{
	const unsigned n = 1u << ((w >> 8) & 15), m = 1u << ((w >> 4) & 15);

	*base = *index = 0;
	*gbr = *stack = 0;
	switch (krppcu_kind[w]) {
	/* @Rn, @-Rn, @(disp,Rn) with Rn in bits 8-11, and the stack forms with the register there */
	case KRK_movbs: case KRK_movws: case KRK_movls: case KRK_movbm: case KRK_movwm: case KRK_movlm:
	case KRK_movls4: case KRK_tas:
	case KRK_ldcmgbr: case KRK_ldcmsr: case KRK_ldcmvbr: case KRK_ldsmmach: case KRK_ldsmmacl: case KRK_ldsmpr:
	case KRK_stcmgbr: case KRK_stcmsr: case KRK_stcmvbr: case KRK_stsmmach: case KRK_stsmmacl: case KRK_stsmpr:
		*base = n;
		break;
	case KRK_movbs0: case KRK_movws0: case KRK_movls0:
		*base = n;
		*index = 1;
		break;
	/* @Rm, @Rm+, @(disp,Rm) with the register in bits 4-7 */
	case KRK_movbl: case KRK_movwl: case KRK_movll: case KRK_movbp: case KRK_movwp: case KRK_movlp:
	case KRK_movbs4: case KRK_movws4: case KRK_movbl4: case KRK_movwl4: case KRK_movll4:
		*base = m;
		break;
	case KRK_movbl0: case KRK_movwl0: case KRK_movll0:
		*base = m;
		*index = 1;
		break;
	case KRK_macl: case KRK_macw:
		*base = n | m;
		break;
	case KRK_movbsg: case KRK_movwsg: case KRK_movlsg: case KRK_movblg: case KRK_movwlg: case KRK_movllg:
		*gbr = 1;
		break;
	case KRK_andm: case KRK_orm: case KRK_xorm: case KRK_tstm:
		*gbr = 1;
		*index = 1;
		break;
	case KRK_trapa: case KRK_rte: case KRK_undecoded:
		*stack = 1;
		break;
	default:
		return 0;
	}
	return 1;
}

/* an address in a data window: High Work RAM (mostly, the inline path) and its mirrors, Low Work RAM (the shared
   stub) and its mirrors, BIOS ROM (reads and ignored writes through C); now and then unaligned (C) */
static u32 data_addr(krppcu_rng *g, int size_align)
{
	static const u32 hw_top[8] = { 0x06000000u, 0x06000000u, 0x06000000u, 0x06000000u, 0x26000000u, 0x07000000u,
				       0x16000000u, 0x37F00000u };
	static const u32 lw_top[4] = { 0x00200000u, 0x00200000u, 0x20200000u, 0x10200000u };
	const u32 r = krppcu_rnd(g) % 100;
	u32 off = KRPPCU_DATA_MID + (krppcu_rnd(g) % 2048) - 1024, a;

	if (r < 55)
		a = hw_top[krppcu_rnd(g) & 7] | off;
	else if (r < 88)
		a = lw_top[krppcu_rnd(g) & 3] | off;
	else
		a = 0x00000800u + (off & 0x3FF);   /* BIOS ROM */
	if ((krppcu_rnd(g) & 7) != 0)
		a &= ~(u32)(size_align - 1);   /* 1 in 8 left as it comes: unaligned for word and long accesses */
	return a;
}

static int access_size(u16 w)
{
	switch (krppcu_kind[w]) {
	case KRK_movbs: case KRK_movbm: case KRK_movbs0: case KRK_movbl: case KRK_movbp: case KRK_movbl0:
	case KRK_movbs4: case KRK_movbl4: case KRK_movbsg: case KRK_movblg: case KRK_tas:
	case KRK_andm: case KRK_orm: case KRK_xorm: case KRK_tstm:
		return 1;
	case KRK_movws: case KRK_movwm: case KRK_movws0: case KRK_movwl: case KRK_movwp: case KRK_movwl0:
	case KRK_movws4: case KRK_movwl4: case KRK_movwsg: case KRK_movwlg: case KRK_macw:
		return 2;
	}
	return 4;
}

/* point the address registers of word w into the windows */
static void addr_regs(SH2_struct *c, krppcu_rng *g, u16 w)
{
	unsigned base, index, r;
	int gbr, stack;
	const int sz = access_size(w);

	if (!krppcu_addr_roles(w, &base, &index, &gbr, &stack))
		return;
	if (index)
		c->regs.R[0] = (u32)(s32)((int)(krppcu_rnd(g) % 128) - 64) & ~(u32)(sz - 1);
	for (r = 0; r < 16; r++)
		if (base & (1u << r)) {
			u32 a = data_addr(g, sz);
			if (r == 0 && index)	/* @(R0,R0): R0 + R0 lands in the window */
				a = (a >> 1) & ~(u32)(sz - 1);
			c->regs.R[r] = a;
		}
	if (gbr)
		c->regs.GBR = data_addr(g, sz) - (krppcu_rnd(g) & 1 ? 0 : 512);
	if (stack) {	/* the stack and the vector table in the windows, as an exception needs them */
		c->regs.R[15] = data_addr(g, 4);
		c->regs.VBR = (data_addr(g, 4) & ~3u) - 512;
	}
}

static u32 value(krppcu_rng *g, int edge)
{
	return edge && (krppcu_rnd(g) & 1) ? krppcu_edge(g) : krppcu_rnd(g);
}

void krppcu_state(SH2_struct *c, krppcu_rng *g, u16 w, int ds, int edge)
{
	/* MACH near the mac.l saturation edges (krppc_selftest.c, U10) */
	static const u32 mach_edge[6] = { 0x00007FFFu, 0x00008000u, 0xFFFF7FFFu, 0xFFFF8000u, 0x00007FFEu,
					  0xFFFF7FFEu };
	static const u32 depth[4] = { 0, 1, 5, 0xFFFF };
	int i;

	for (i = 0; i < 16; i++)
		c->regs.R[i] = value(g, edge);
	c->regs.SR.all = krppcu_rnd(g) & 0x3F3;
	c->regs.GBR = value(g, edge);
	c->regs.VBR = value(g, edge);
	c->regs.MACH = (krppcu_rnd(g) & 3) == 0 ? mach_edge[krppcu_rnd(g) % 6] : value(g, edge);
	c->regs.MACL = value(g, edge);
	c->regs.PR = value(g, edge);
	c->regs.PC = KRPPCU_PC;
	addr_regs(c, g, w);
	if (ds >= 0)
		addr_regs(c, g, (u16)ds);
	c->cycles = 1000 + (krppcu_rnd(g) & 0xFF);
	/* the budget: mostly ending inside or right after the block (the exits that leave), else far */
	c->target_cycles = c->cycles + ((krppcu_rnd(g) & 1) ? 1 + (krppcu_rnd(g) & 7) : 100000);
	c->doNotInterrupt = 0;
	c->isAccessingCPUBUS = (krppcu_rnd(g) & 7) != 0;
	c->isDelayed = 0;
	c->interruptReturnAddress = (krppcu_rnd(g) & 3) == 0 ? 0x06005000u : 0;
	c->branchDepth = (s16)depth[krppcu_rnd(g) & 3];
	/* the open rows: the same as the accesses' rows or not */
	lastHWRamBankCol = (krppcu_rnd(g) & 1) ? (KRPPCU_DATA_MID >> 10) & 0x3FF : krppcu_rnd(g) & 0x3FF;
	lastLWRamBankCol = (krppcu_rnd(g) & 1) ? (KRPPCU_DATA_MID >> 11) & 0x1FF : krppcu_rnd(g) & 0x1FF;
	/* page tags of the data windows: mostly plain data, now and then code or a watch bit (stores through C) */
	for (i = 0; i < (int)(KRPPCU_WIN >> 8); i++) {
		const u32 t = krppcu_rnd(g);
		krblk_codepg[0][(KRPPCU_DATA_OFF >> 8) + i] = (t & 15) == 0 ? (u8)((t >> 4) & 15) : 0;
		krblk_codepg[1][(KRPPCU_DATA_OFF >> 8) + i] = (t & 0x300) == 0 ? (u8)((t >> 12) & 15) : 0;
	}
}
