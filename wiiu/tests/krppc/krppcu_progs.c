/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: the own programs (krppcu_progs.h). Each gets its devices ready, stores to the port's GO, uses every register of its
 * devices with every size and addressing form, and stores to STOP. R14 is the port, R10 the sum of everything read, R15 the
 * stack; R0-R7 are scratch. No Work RAM is written before GO: the log's start is the image. */
#include <stdio.h>
#include <string.h>
#include "krppcu_progs.h"
#include "krprog.h"

#define CODE 0x06010000u	/* the master's program */
#define CODE2 0x06018000u	/* the slave's */
#define VBR 0x06020000u
#define VBR2 0x06021000u
#define DATA 0x06030000u	/* what the DMAs read and write */
#define STACK 0x0603F000u
#define STACK2 0x0603E000u

//////////////////////////////////////////////////////////////////////////////
// the image

u8 krprog_image[KRPROG_IMAGE_MAX];
u32 krprog_image_size;
static int broken;

static void im32(u32 v)
{
	int i;
	if (krprog_image_size + 4 > KRPROG_IMAGE_MAX) {
		broken = 1;
		return;
	}
	for (i = 24; i >= 0; i -= 8)
		krprog_image[krprog_image_size++] = (u8)(v >> i);
}

static void im_at(u32 at, u32 v)
{
	int i;
	for (i = 0; i < 4; i++)
		krprog_image[at + (u32)i] = (u8)(v >> (24 - 8 * i));
}

/* words (32 bits) at a Work RAM address */
static void im_data(u32 addr, const u32 *v, u32 n)
{
	im32(addr);
	im32(4 * n);
	while (n--)
		im32(*v++);
}

static void im_regs(int slave, u32 pc, u32 sr, u32 vbr, u32 sp)
{
	const u32 at = 8 + (slave ? 4u * KRPROG_REGS : 0);
	im_at(at + 4 * 14, KRPROG_PORT);
	im_at(at + 4 * 15, sp);
	im_at(at + 64, sr);
	im_at(at + 72, vbr);
	im_at(at + 88, pc);
	if (slave)
		im_at(4, KRPROG_SLAVE);
}

//////////////////////////////////////////////////////////////////////////////
// the program writer: the assembler, with constants in literal pools and accesses in every addressing form

typedef struct {
	kla a;
	struct { int at; u32 v; } lit[128];
	int nlit, lab, form;
} prg;
static prg M, S;	/* master, slave */

static void w(prg *p, unsigned op) { kla_w(&p->a, (u16)op); }
static int label(prg *p) { return p->lab++; }
static void here(prg *p, int l) { kla_label(&p->a, l); }
static void br(prg *p, u16 op, int l) { kla_br(&p->a, op, l); }

static void begin(prg *p, u32 base)
{
	kla_init(&p->a, base);
	p->nlit = p->lab = p->form = 0;
}

/* the constants used so far (through: the program goes on behind them) */
static void pool(prg *p, int through)
{
	int l = 0, i;
	if (!p->nlit)
		return;
	if (through) {
		l = label(p);
		br(p, SH_BRA, l);
		w(p, SH_NOP);
	}
	if (p->a.n & 1)
		w(p, SH_NOP);
	for (i = 0; i < p->nlit; i++) {
		const int at = p->lit[i].at, d = (p->a.n - ((at & ~1) + 2)) / 2;
		if (d > 255)
			broken = 1;
		p->a.w[at] |= (u16)d;
		w(p, p->lit[i].v >> 16);
		w(p, p->lit[i].v & 0xFFFF);
	}
	p->nlit = 0;
	if (through)
		here(p, l);
}

/* Rn = v */
static void li(prg *p, int n, u32 v)
{
	if ((s32)v >= -128 && (s32)v < 128) {
		w(p, SH_MOVI(v, n));
		return;
	}
	if (p->nlit && (p->nlit >= 100 || p->a.n - p->lit[0].at > 250))
		pool(p, 1);
	p->lit[p->nlit].at = p->a.n;
	p->lit[p->nlit++].v = v;
	w(p, 0xD000u | (unsigned)n << 8);
}

/* a pool now if the next n words might need one (before a loop) */
static void room(prg *p, int n)
{
	if (p->nlit && p->a.n - p->lit[0].at + n > 300)
		pool(p, 1);
}

static void ldc_gbr(prg *p, u32 v)
{
	li(p, 0, v);
	w(p, 0x401E);
}

/* store v to addr (size 0, 1, 2 = 1, 2, 4 bytes), the addressing forms in turn */
static void wr(prg *p, int size, u32 addr, u32 v)
{
	const int b = 1 << size;
	switch (p->form++ % 5) {
	case 0:
		li(p, 1, addr);
		li(p, 2, v);
		w(p, 0x2000u | 1 << 8 | 2 << 4 | (unsigned)size);	/* mov R2,@R1 */
		break;
	case 1:
		li(p, 1, addr - 3u * (u32)b);
		li(p, 0, v);
		w(p, size == 2 ? 0x1103u : 0x8013u | (unsigned)size << 8 | 1 << 4);	/* mov R0,@(3 * b,R1) */
		break;
	case 2:
		li(p, 1, addr - 0x40);
		li(p, 2, v);
		w(p, SH_MOVI(0x40, 0));
		w(p, 0x0004u | 1 << 8 | 2 << 4 | (unsigned)size);	/* mov R2,@(R0,R1) */
		break;
	case 3:
		li(p, 1, addr + (u32)b);
		li(p, 2, v);
		w(p, 0x2004u | 1 << 8 | 2 << 4 | (unsigned)size);	/* mov R2,@-R1 */
		break;
	default:
		ldc_gbr(p, addr - 5u * (u32)b);
		li(p, 0, v);
		w(p, 0xC005u | (unsigned)size << 8);	/* mov R0,@(5 * b,GBR) */
	}
}

static void sum(prg *p, int r)
{
	w(p, 0x4A04);	/* rotl R10 */
	w(p, SH_ADD(r, 10));
}

static void rd(prg *p, int size, u32 addr)
{
	const int b = 1 << size;
	int r = 2;
	switch (p->form++ % 5) {
	case 0:
		li(p, 1, addr);
		w(p, 0x6210u | (unsigned)size);		/* mov @R1,R2 */
		break;
	case 1:
		li(p, 1, addr - 3u * (u32)b);
		if (size == 2)
			w(p, 0x5213);			/* mov.l @(12,R1),R2 */
		else {
			w(p, 0x8413u | (unsigned)size << 8);
			r = 0;
		}
		break;
	case 2:
		li(p, 1, addr - 0x40);
		w(p, SH_MOVI(0x40, 0));
		w(p, 0x021Cu | (unsigned)size);		/* mov @(R0,R1),R2 */
		break;
	case 3:
		li(p, 1, addr);
		w(p, 0x6214u | (unsigned)size);		/* mov @R1+,R2 */
		break;
	default:
		ldc_gbr(p, addr - 5u * (u32)b);
		w(p, 0xC405u | (unsigned)size << 8);	/* mov @(5 * b,GBR),R0 */
		r = 0;
	}
	sum(p, r);
}

static void mark(prg *p, u32 v)
{
	li(p, 2, v);
	w(p, 0x1E21);	/* mov.l R2,@(4,R14) */
}

static void stop(prg *p)
{
	w(p, 0x1EE3);
	w(p, SH_SELF);
	w(p, SH_NOP);
	pool(p, 0);
}

/* about 4 * n cycles */
static void pause(prg *p, int n)
{
	int l;
	li(p, 4, (u32)n);
	l = label(p);
	here(p, l);
	w(p, SH_DT(4));
	br(p, SH_BF, l);
}

/* the recording begins with the next slice: past the end of this one */
static void go(prg *p)
{
	w(p, 0x1EE2);
	pause(p, 150);
}

/* until (@addr & mask) is not 0 (set) / is 0, read every `gap` * 4 cycles; the value goes into the sum at the end */
static void until(prg *p, int size, u32 addr, u32 mask, int set, int gap)
{
	int l;
	room(p, 24);
	li(p, 5, addr);
	li(p, 6, mask);
	l = label(p);
	here(p, l);
	if (gap)
		pause(p, gap);
	w(p, 0x6750u | (unsigned)size);	/* mov @R5,R7 */
	w(p, 0x2678);			/* tst R7,R6 */
	br(p, set ? SH_BT : SH_BF, l);
	sum(p, 7);
}

/* until the VDP2 is at a line (EXTEN read: latch, VCNT) */
static void line(prg *p, int n, int gap)
{
	int l;
	room(p, 24);
	li(p, 5, 0x25F80000);
	li(p, 6, (u32)n);
	l = label(p);
	here(p, l);
	if (gap)
		pause(p, gap);
	w(p, 0x8551);	/* mov.w @(2,R5),R0 */
	w(p, 0x8555);	/* mov.w @(10,R5),R0 */
	w(p, 0x3600);	/* cmp/eq R0,R6 */
	br(p, SH_BF, l);
}

/* tst.b, or.b, and.b, xor.b on a byte, tas.b: a read and a write of the device in one instruction */
static void rmw(prg *p, u32 addr, int tas)
{
	ldc_gbr(p, addr - 4);
	w(p, SH_MOVI(4, 0));
	w(p, 0xCF81);	/* or.b #0x81,@(R0,GBR) */
	w(p, 0xCD8F);	/* and.b */
	w(p, 0xCE3C);	/* xor.b */
	w(p, 0xCC04);	/* tst.b */
	w(p, 0x0029);	/* movt R0 */
	sum(p, 0);
	if (tas) {
		li(p, 1, addr + 1);
		w(p, 0x411B);	/* tas.b @R1 */
		w(p, 0x0029);
		sum(p, 0);
	}
}

/* RAM of a device: every size written and read back through both mirrors, the multiply-accumulate reads, control registers
   stored and loaded, in a delay slot */
static void ram(prg *p, u32 base, u32 v)
{
	int s, i, l;
	for (s = 0; s < 3; s++)
		for (i = 0; i < 5; i++)
			wr(p, s, base + 0x100u + 0x40u * (u32)s + 4u * (u32)i, v + 0x01010101u * (u32)(s * 5 + i));
	for (s = 0; s < 3; s++)
		for (i = 0; i < 5; i++)
			rd(p, s, (base & ~(i & 1 ? 0x20000000u : 0)) + 0x100u + 0x40u * (u32)s + 4u * (u32)i);
	rmw(p, base + 0x120, 1);
	li(p, 1, base + 0x100);
	li(p, 2, base + 0x140);
	w(p, 0x0028);	/* clrmac */
	w(p, 0x021F);	/* mac.l @R1+,@R2+ */
	w(p, 0x421F);	/* mac.w @R1+,@R2+ */
	w(p, 0x001A);	/* sts MACL,R0 */
	sum(p, 0);
	li(p, 1, base + 0x1B0);
	w(p, 0x4102);	/* sts.l MACH,@-R1 */
	w(p, 0x4112);	/* sts.l MACL,@-R1 */
	w(p, 0x4113);	/* stc.l GBR,@-R1 */
	w(p, 0x4117);	/* ldc.l @R1+,GBR */
	w(p, 0x4116);	/* lds.l @R1+,MACL */
	w(p, 0x0012);	/* stc GBR,R0 */
	sum(p, 0);
	/* a copy loop, the last store in the delay slot */
	room(p, 24);
	li(p, 1, base + 0x100);
	li(p, 2, base + 0x1C0);
	li(p, 4, 6);
	l = label(p);
	here(p, l);
	w(p, 0x6016);			/* mov.l @R1+,R0 */
	w(p, SH_DT(4));
	w(p, SH_ADDI(4, 2));
	br(p, SH_BFS, l);
	w(p, SH_MOVLS(0, 2));
}

/* the program is done: into the image */
static void put(prg *p)
{
	int i;
	if (kla_end(&p->a) != 0)
		broken = 1;
	im32(p->a.base);
	im32((u32)(p->a.n + 1) / 2 * 4);
	for (i = 0; i < p->a.n; i += 2)
		im32((u32)p->a.w[i] << 16 | (i + 1 < p->a.n ? p->a.w[i + 1] : 0));
}

//////////////////////////////////////////////////////////////////////////////
// p_vdp1: registers, VRAM, both pixel sizes of the frame buffer, a list drawn at once and one drawn at the frame change

#define V1 0x25D00000u
#define V1RAM 0x25C00000u
#define V1FB 0x25C80000u

/* a command table of 5: system clip, local coordinates, polygon, line, end */
static void v1_list(prg *p)
{
	static const u16 cmd[5][16] = {
		{ 0x0009, 0, 0, 0, 0, 0, 0, 0, 0, 0, 319, 223, 0, 0, 0, 0 },
		{ 0x000A, 0, 0, 0, 0, 0, 8, 8, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ 0x0004, 0, 0x00C0, 0x83FF, 0, 0, 10, 10, 60, 10, 60, 40, 10, 40, 0, 0 },
		{ 0x0006, 0, 0x00C0, 0xFC1F, 0, 0, 5, 50, 90, 70, 0, 0, 0, 0, 0, 0 },
		{ 0x8000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
	};
	int c, i;
	for (c = 0; c < 5; c++)
		for (i = 0; i < 16; i += 2)
			if (c & 1)
				wr(p, 2, V1RAM + 0x20u * (u32)c + 2u * (u32)i, (u32)cmd[c][i] << 16 | cmd[c][i + 1]);
			else if (cmd[c][i] | cmd[c][i + 1]) {
				wr(p, 1, V1RAM + 0x20u * (u32)c + 2u * (u32)i, cmd[c][i]);
				wr(p, 1, V1RAM + 0x20u * (u32)c + 2u * (u32)i + 2, cmd[c][i + 1]);
			}
}

static void v1_registers(prg *p)
{
	static const u16 val[7] = { 0, 0, 0, 0x8421, 0, 0x50DF, 0 };	/* TVMR FBCR PTMR EWDR EWLR EWRR ENDR */
	int i;
	for (i = 0; i < 7; i++) {
		wr(p, 1, V1 + 2u * (u32)i, val[i]);
		wr(p, 0, V1 + 2u * (u32)i, 0x55);	/* only words reach the VDP1 */
		if (!(i & 1))
			wr(p, 2, V1 + 2u * (u32)i, 0x5555AAAA);
	}
	for (i = 8; i < 12; i++) {		/* EDSR LOPR COPR MODR */
		rd(p, 1, V1 + 2u * (u32)i);
		rd(p, 0, V1 + 2u * (u32)i);
		if (!(i & 1))
			rd(p, 2, V1 + 2u * (u32)i);
	}
	for (i = 0; i < 8; i++)
		rd(p, 1, V1 + 2u * (u32)i);	/* write-only ones */
}

static void p_vdp1(void)
{
	prg *const p = &M;
	begin(p, CODE);
	line(p, 238, 0);	/* shortly before the frame's end */
	go(p);
	mark(p, 0x11);
	v1_registers(p);
	mark(p, 0x12);
	ram(p, V1RAM + 0x8000, 0x10203040);
	v1_list(p);
	mark(p, 0x13);
	ram(p, V1FB + 0x4000, 0x7C1F03E0);
	wr(p, 1, V1, 1);			/* TVMR: 8 bits a pixel, other handlers in the map */
	ram(p, V1FB + 0x8000, 0x11223344);
	wr(p, 1, V1, 0);
	ram(p, V1FB + 0xC000, 0x55667788);
	mark(p, 0x14);
	wr(p, 1, V1 + 4, 1);			/* PTMR: draw now */
	until(p, 1, V1 + 0x10, 2, 1, 60);	/* EDSR: the end bit */
	rd(p, 1, V1 + 0x14);
	rd(p, 2, V1FB + 0x2420);
	mark(p, 0x15);
	wr(p, 1, V1 + 2, 3);			/* FBCR: manual change, */
	wr(p, 1, V1 + 4, 2);			/* PTMR: and a drawing with it */
	line(p, 1, 200);
	until(p, 1, V1 + 0x10, 2, 1, 100);
	rd(p, 1, V1 + 0x12);
	rd(p, 1, V1 + 0x14);
	wr(p, 1, V1 + 0xC, 0);			/* ENDR */
	mark(p, 0x16);
	stop(p);
	put(p);
	im_regs(0, CODE, 0xF0, VBR, STACK);
}

static const krprog_need need_vdp1[] = {
	{ "registers_written", 0x05D00000, 0x05D0000E, 2, PW1 | PW2 },
	{ "registers_read", 0x05D00000, 0x05D00018, 2, PR2 },
	{ "status_read", 0x05D00010, 0x05D00018, 4, PR1 | PR2 | PR4 },
	{ "command_table", 0x05C00000, 0x05C000A0, 0x20, PW2 | PW4 | KRPPCU_ANY },
	{ "vram_bytes", 0x05C08100, 0x05C08114, 4, PRW1 },
	{ "vram_words", 0x05C08140, 0x05C08154, 4, PRW2 },
	{ "vram_longs", 0x05C08180, 0x05C08194, 4, PRW4 },
	{ "frame_buffer_16_bytes", 0x05C84100, 0x05C84114, 4, PRW1 },
	{ "frame_buffer_16_words", 0x05C84140, 0x05C84154, 4, PRW2 },
	{ "frame_buffer_16_longs", 0x05C84180, 0x05C84194, 4, PRW4 },
	{ "frame_buffer_8_bytes", 0x05C88100, 0x05C88114, 4, PRW1 },
	{ "frame_buffer_8_words", 0x05C88140, 0x05C88154, 4, PRW2 },
	{ "frame_buffer_8_longs", 0x05C88180, 0x05C88194, 4, PRW4 },
	{ NULL, 0, 0, 0, 0 }
};
static const u16 marks_vdp1[] = { 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0 };

//////////////////////////////////////////////////////////////////////////////
// interrupts: every vector its own entry, which stores R12 + the vector to the port's mark

#define HANDLERS 0x06014000u	/* the master's, the slave's 4 KB on */
#define IMS 0x25FE00A0u

static void sr(prg *p, u32 v)
{
	li(p, 0, v);
	w(p, 0x400E);
}

/* vectors 0 to 0x5F of a CPU; the master's handlers also read the SCU's status and acknowledge the A-bus */
static void handlers(int slave, u32 vbr)
{
	static prg h;
	static u32 table[0x60];
	const u32 base = HANDLERS + (slave ? 0x1000u : 0);
	int v, common;
	begin(&h, base);
	common = label(&h);
	for (v = 0; v < 0x60; v++) {
		table[v] = base + 2u * (u32)h.a.n;
		w(&h, 0x2F06);			/* mov.l R0,@-R15 */
		w(&h, SH_MOVI(v, 0));
		br(&h, SH_BRA, common);
		w(&h, SH_ADD(12, 0));
	}
	here(&h, common);
	w(&h, 0x1E01);				/* mov.l R0,@(4,R14) */
	if (!slave) {
		w(&h, 0x2F16);
		li(&h, 1, IMS + 4);
		w(&h, 0x6012);			/* mov.l @R1,R0: IST */
		w(&h, SH_ADD(0, 11));
		w(&h, SH_MOVI(1, 0));
		w(&h, 0x1101);			/* mov.l R0,@(4,R1): AIACK */
		w(&h, 0x61F6);
	}
	w(&h, 0x60F6);				/* mov.l @R15+,R0 */
	w(&h, 0x002B);				/* rte */
	w(&h, SH_ADDI(1, 11));
	pool(&h, 0);
	put(&h);
	im_data(vbr, table, 0x60);
}

/* the master takes the SCU's own vectors (ICR, inside the SH-2) */
static void scu_vectors(prg *p)
{
	li(p, 1, 0xFFFFFEE0);
	w(p, SH_MOVI(1, 2));
	w(p, SH_MOVWS(2, 1));
}

//////////////////////////////////////////////////////////////////////////////
// p_vdp2: every register, the VRAM banks and the colour RAM in its three modes, in the picture and in the V-blank, both CPUs

#define V2 0x25F80000u
#define V2RAM 0x25E00000u
#define V2CRAM 0x25F00000u

static void p_vdp2(void)
{
	prg *p = &M;
	static u32 regs[0x120 / 4];
	int i, l;

	for (i = 0; i < 0x120 / 4; i++)
		regs[i] = i == 0 ? 0x80000000u : i == 1 || i == 2 ? 0 : i == 3 ? 0x1327u : i < 8 ? 0x01234567u : (u32)i * 0x00010001u;
	begin(p, CODE);
	line(p, 218, 0);
	go(p);
	mark(p, 0x21);
	for (i = 0; i < 0x120; i += 2)
		wr(p, 1, V2 + (u32)i, regs[i / 4] >> (i & 2 ? 0 : 16) & 0xFFFF);
	mark(p, 0x22);
	room(p, 24);			/* the same as a game writes them: from a table in Work RAM, 32 bits at a time */
	li(p, 1, DATA);
	li(p, 2, V2);
	li(p, 4, 0x120 / 4);
	l = label(p);
	here(p, l);
	w(p, 0x6016);
	w(p, SH_MOVLS(0, 2));
	w(p, SH_DT(4));
	br(p, SH_BFS, l);
	w(p, SH_ADDI(4, 2));
	for (i = 0; i < 0x10; i += 2)
		rd(p, 1, V2 + (u32)i);
	for (i = 0; i < 0x10; i += 4) {
		rd(p, 0, V2 + (u32)i);
		rd(p, 2, V2 + (u32)i);
		wr(p, 0, V2 + 0x70 + (u32)i, 0x11);	/* bytes do nothing */
	}
	wr(p, 1, V2 + 0x20, 0);			/* BGON: no screens */
	mark(p, 0x23);
	until(p, 1, V2 + 4, 4, 1, 12);		/* TVSTAT: H-blank */
	until(p, 1, V2 + 4, 4, 0, 12);
	ram(p, V2RAM + 0x1000, 0x01020304);
	ram(p, V2RAM + 0x21000, 0x11121314);
	mark(p, 0x24);
	for (i = 0; i < 3; i++) {
		wr(p, 1, V2 + 0xE, 0x0327u | (u32)i << 12);	/* RAMCTL: the colour mode */
		ram(p, V2CRAM + 0x200u * (u32)i, 0x7FFF03E0);
	}
	mark(p, 0x25);
	until(p, 1, V2 + 4, 8, 1, 100);		/* V-blank */
	ram(p, V2RAM + 0x41000, 0x21222324);
	ram(p, V2RAM + 0x61000, 0x31323334);
	until(p, 1, V2 + 4, 8, 0, 150);
	line(p, 2, 100);
	mark(p, 0x26);
	stop(p);
	put(p);
	im_data(DATA, regs, 0x120 / 4);

	p = &S;				/* the slave: the same RAMs meanwhile */
	begin(p, CODE2);
	l = label(p);
	here(p, l);
	for (i = 0; i < 4; i++) {
		rd(p, i % 3, V2RAM + 0x21100u + 0x20000u * (u32)(i & 1) + 4u * (u32)i);
		wr(p, 1 + (i & 1), V2RAM + 0x2000u + 0x20000u * (u32)i, 0x0F0F0101u * (u32)i);
		pause(p, 100);
	}
	rd(p, 1, V2CRAM + 0x100);
	rd(p, 1, V2 + 4);
	pool(p, 1);
	pause(p, 120);
	pool(p, 1);
	br(p, SH_BRA, l);
	w(p, SH_NOP);
	put(p);
	im_regs(0, CODE, 0xF0, VBR, STACK);
	im_regs(1, CODE2, 0xF0, VBR2, STACK2);
}

#define NEED_RAM(what, at) \
	{ what "_bytes", (at) + 0x100, (at) + 0x114, 4, PRW1 }, { what "_words", (at) + 0x140, (at) + 0x154, 4, PRW2 }, \
	{ what "_longs", (at) + 0x180, (at) + 0x194, 4, PRW4 }
static const krprog_need need_vdp2[] = {
	{ "registers_words", 0x05F80000, 0x05F80120, 2, PW2 },
	{ "registers_longs", 0x05F80000, 0x05F80120, 4, PW4 },
	{ "registers_read", 0x05F80000, 0x05F80010, 2, PR2 },
	{ "registers_read_other_sizes", 0x05F80000, 0x05F80010, 4, PR1 | PR4 },
	NEED_RAM("vram_a0", 0x05E01000), NEED_RAM("vram_a1", 0x05E21000), NEED_RAM("vram_b0", 0x05E41000),
	NEED_RAM("vram_b1", 0x05E61000), NEED_RAM("colour_ram_mode_0", 0x05F00000), NEED_RAM("colour_ram_mode_1", 0x05F00200),
	NEED_RAM("colour_ram_mode_2", 0x05F00400),
	{ NULL, 0, 0, 0, 0 }
};
static const u16 marks_vdp2[] = { 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0 };

//////////////////////////////////////////////////////////////////////////////
// p_scsp: sound RAM with a 68000 program in it that counts, slot, common and DSP registers, sound requests to the SH-2

#define SND 0x25A00000u
#define SCSP 0x25B00000u
#define SMPC 0x20100000u

static void smpc(prg *p, u32 cmd, int wait)
{
	mark(p, 0x300 | cmd);
	wr(p, 0, SMPC + 0x63, 1);
	wr(p, 0, SMPC + 0x1F, cmd);
	until(p, 0, SMPC + 0x63, 1, 0, 20);
	pause(p, wait);
	rd(p, 0, SMPC + 0x5F);
}

static void p_scsp(void)
{
	static const u16 m68k[8] = { 0, 0x1000, 0, 0x0400, 0x52B8, 0x0700, 0x60FA, 0x4E71 };	/* SP, PC; addq.l #1,$700; bra */
	prg *const p = &M;
	int i;

	begin(p, CODE);
	scu_vectors(p);
	li(p, 12, 0x100);
	line(p, 205, 0);			/* the sound side runs once a frame: both waits below end with the next one */
	go(p);
	mark(p, 0x31);
	ram(p, SND + 0x10000, 0x00400080);
	for (i = 0; i < 8; i++)
		wr(p, 1, SND + (i < 4 ? 0 : 0x400 - 8) + 2u * (u32)i, m68k[i]);
	mark(p, 0x32);
	for (i = 0; i < 12; i++) {		/* slots 0 (words), 5 (longs), 31 (bytes) */
		static const u16 slot[12] = { 0x0020, 0, 0, 0x0100, 0x1F00, 0x0000, 0x0040, 0, 0x0000, 0, 0, 0x8000 };
		wr(p, 1, SCSP + 2u * (u32)i, slot[i]);
		rd(p, 1, SCSP + 2u * (u32)i);
		if (!(i & 1)) {
			wr(p, 2, SCSP + 0xA0 + 2u * (u32)i, (u32)slot[i] << 16 | slot[i + 1]);
			rd(p, 2, SCSP + 0xA0 + 2u * (u32)i);
		}
		wr(p, 0, SCSP + 0x3E0 + 2u * (u32)i, slot[i] >> 8 & 7);
		wr(p, 0, SCSP + 0x3E1 + 2u * (u32)i, slot[i] & 0xFF);
		rd(p, 0, SCSP + 0x3E1 + 2u * (u32)i);
	}
	wr(p, 1, SCSP, 0x1820);			/* slot 0: key on */
	mark(p, 0x33);
	for (i = 0; i < 0x30; i += 2) {		/* common registers: no DMA, no 68000 interrupts, the master volume */
		wr(p, 1, SCSP + 0x400 + (u32)i, i == 0 ? 0x0208 : i >= 0x18 && i < 0x1E ? 0x0700 : i == 0x22 || i == 0x2E ? 0x07FF : 0);
		rd(p, 1, SCSP + 0x400 + (u32)i);
	}
	wr(p, 0, SCSP + 0x401, 0x07);
	rd(p, 0, SCSP + 0x409);
	wr(p, 2, SCSP + 0x424, 0);
	rd(p, 2, SCSP + 0x41C);
	mark(p, 0x34);
	for (i = 0; i < 4; i++) {		/* the DSP: COEF MADRS MPRO, TEMP MEMS MIXS EFREG EXTS */
		static const u16 at[8] = { 0x700, 0x780, 0x800, 0xC00, 0xE00, 0xE80, 0xEC0, 0xEE0 };
		wr(p, 1, SCSP + at[i] + 4, 0x10u * (u32)i);
		rd(p, 1, SCSP + at[i] + 4);
		rd(p, 1, SCSP + at[4 + i] + 4);
		wr(p, 2, SCSP + at[i & 2] + 8, 0);
	}
	smpc(p, 0x06, 100);			/* SNDON */
	mark(p, 0x35);
	wr(p, 2, IMS, 0xBFFF & ~0x40u);
	sr(p, 0);
	wr(p, 1, SCSP + 0x42A, 0x20);		/* MCIEB, MCIPD: a request by the SH-2 itself */
	wr(p, 1, SCSP + 0x42C, 0x20);
	pause(p, 300);
	rd(p, 1, SCSP + 0x42C);
	wr(p, 1, SCSP + 0x42E, 0x20);
	li(p, 12, 0x200);
	wr(p, 1, SCSP + 0x418, 0x00FC);		/* timer A: 4 samples */
	wr(p, 1, SCSP + 0x42E, 0x7FF);
	wr(p, 1, SCSP + 0x42A, 0x40);
	until(p, 2, SND + 0x700, 0xFFFFFFF0, 1, 200);	/* the 68000 counts */
	rd(p, 1, SND + 0x702);
	until(p, 1, SCSP + 0x42C, 0x40, 1, 200);
	pause(p, 300);
	wr(p, 1, SCSP + 0x42A, 0);
	wr(p, 1, SCSP + 0x42E, 0x7FF);
	sr(p, 0xF0);
	rd(p, 2, SND + 0x700);
	smpc(p, 0x07, 100);			/* SNDOFF */
	wr(p, 1, SCSP, 0x1000);
	mark(p, 0x36);
	stop(p);
	put(p);
	handlers(0, VBR);
	im_regs(0, CODE, 0xF0, VBR, STACK);
}

static const krprog_need need_scsp[] = {
	NEED_RAM("sound_ram", 0x05A10000),
	{ "slot_0", 0x05B00000, 0x05B00018, 2, PRW2 },
	{ "slot_5", 0x05B000A0, 0x05B000B8, 4, PRW4 },
	{ "slot_31", 0x05B003E1, 0x05B003F9, 2, PRW1 },
	{ "common_registers", 0x05B00400, 0x05B00430, 2, PRW2 },
	{ "common_bytes", 0x05B00401, 0x05B00402, 1, PW1 },
	{ "common_longs", 0x05B0041C, 0x05B00428, 8, KRPPCU_ANY | PRW4 },
	{ "dsp_coef_madrs_mpro", 0x05B00704, 0x05B00805, 0x80, PRW2 },
	{ "dsp_temp", 0x05B00C04, 0x05B00C05, 1, PRW2 },
	{ "dsp_mems_mixs", 0x05B00E04, 0x05B00E85, 0x80, PR2 },
	{ "dsp_efreg_exts", 0x05B00EC4, 0x05B00EE5, 0x20, PR2 },
	{ "counter_of_the_68000", 0x05A00700, 0x05A00701, 1, PR4 },
	{ NULL, 0, 0, 0, 0 }
};
static const u16 marks_scsp[] = { 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x146, 0x246, 0x306, 0x307, 0 };

//////////////////////////////////////////////////////////////////////////////
// p_scuirq: every SCU vector. Marks 1xx: raised by the devices themselves; 2xx: each of the 30 raised by the port (no device of
// the core raises the pad interrupt, DMA illegal and external 1 to 15); 3xx: several waiting, the mask lowered in steps

static void dma(prg *p, int ch, u32 from, u32 to, u32 n, u32 add)
{
	const u32 r = 0x25FE0000u + 0x20u * (u32)ch;
	wr(p, 2, r, from);
	wr(p, 2, r + 4, to);
	wr(p, 2, r + 8, n);
	wr(p, 2, r + 0xC, add);			/* 101: 2 bytes a word on the B bus; 102: 4 a long in Work RAM */
	wr(p, 2, r + 0x14, 7);
	wr(p, 2, r + 0x10, 0x101);
}

static void p_scuirq(void)
{
	static u32 data[32];
	static const u8 late[9] = { 0, 28, 19, 4, 15, 8, 6, 20, 2 };
	prg *p = &M;
	int i, l;

	for (i = 0; i < 32; i++)
		data[i] = 0x01000193u * (u32)(i + 1);
	begin(p, CODE);
	scu_vectors(p);
	li(p, 12, 0x100);
	wr(p, 1, V1RAM, 0x8000);			/* an empty list */
	wr(p, 2, 0x25FE0080, 0x8000);			/* the DSP: end with an interrupt */
	wr(p, 2, 0x25FE0084, 0xF8000000);
	wr(p, 2, 0x25FE0084, 0xF8000000);
	wr(p, 1, SCSP + 0x42A, 0x20);
	line(p, 221, 0);
	go(p);
	mark(p, 0x41);
	wr(p, 2, 0x25FE0090, 0);			/* T0C, T1S, T1MD */
	wr(p, 2, 0x25FE0094, 0x40);
	wr(p, 2, 0x25FE0098, 1);
	wr(p, 2, IMS + 8, 1);				/* AIACK */
	wr(p, 2, IMS, 0);				/* everything unmasked */
	sr(p, 0);
	wr(p, 2, 0x25FE0080, 0x18000);
	pause(p, 150);
	wr(p, 1, V1 + 4, 1);
	pause(p, 150);
	wr(p, 1, SCSP + 0x42C, 0x20);
	pause(p, 150);
	dma(p, 0, DATA, 0x25C20000, 0x40, 0x101);
	pause(p, 150);
	dma(p, 1, 0x25C20000, DATA + 0x400, 0x40, 0x102);
	pause(p, 150);
	dma(p, 2, 0x25C20000, DATA + 0x800, 0x20, 0x102);
	pause(p, 150);
	wr(p, 1, 0x2589000C, 0xFFFF);			/* the CD block's mask: a cause is waiting */
	pause(p, 100);
	wr(p, 1, 0x2589000C, 0);
	wr(p, 0, SMPC + 1, 1);				/* INTBACK, status only */
	wr(p, 0, SMPC + 3, 0);
	wr(p, 0, SMPC + 5, 0xF0);
	wr(p, 0, SMPC + 0x63, 1);
	wr(p, 0, SMPC + 0x1F, 0x10);
	line(p, 2, 50);					/* through V-blank-IN and V-blank-OUT */
	pause(p, 300);
	mark(p, 0x42);
	li(p, 12, 0x200);
	wr(p, 2, 0x25FE0098, 0);
	room(p, 24);
	li(p, 8, 0);
	li(p, 9, 30);
	l = label(p);
	here(p, l);
	w(p, SH_MOVLS(8, 14));				/* raise: taken right after this store */
	w(p, SH_ADD(8, 10));
	pause(p, 140);
	w(p, SH_ADDI(1, 8));
	w(p, 0x3890);					/* cmp/eq R9,R8 */
	br(p, SH_BF, l);
	mark(p, 0x43);
	sr(p, 0xF0);
	li(p, 12, 0x300);
	wr(p, 2, IMS, 0x8006);				/* external, V-blank-OUT and H-blank masked for now */
	for (i = 0; i < 9; i++)				/* V-blank-IN first: the core passes it on to the slave only while the master holds it off */
		wr(p, 2, KRPROG_PORT, late[i]);
	pause(p, 150);
	rd(p, 2, IMS + 4);
	for (i = 14; i >= 0; i--) {
		sr(p, (u32)i << 4);
		pause(p, 140);
	}
	wr(p, 2, IMS, 6);				/* the external ones now */
	pause(p, 150);
	wr(p, 2, IMS + 8, 1);
	pause(p, 150);
	wr(p, 2, IMS + 4, 0);
	rd(p, 2, IMS + 4);
	sr(p, 0xF0);
	mark(p, 0x44);
	stop(p);
	put(p);
	handlers(0, VBR);
	handlers(1, VBR2);
	im_data(DATA, data, 32);

	p = &S;			/* V-blank-IN and H-blank-IN by auto vector (0x43, 0x41); sleeps between them */
	begin(p, CODE2);
	li(p, 12, 0x800);
	line(p, 222, 0);
	sr(p, 0);
	l = label(p);
	here(p, l);
	w(p, 0x001B);		/* sleep */
	w(p, SH_ADDI(1, 10));
	br(p, SH_BRA, l);
	w(p, SH_NOP);
	pool(p, 0);
	put(p);
	im_regs(0, CODE, 0xF0, VBR, STACK);
	im_regs(1, CODE2, 0xF0, VBR2, STACK2);
}

static const krprog_need need_scuirq[] = {
	{ "dma_registers", 0x05FE0000, 0x05FE0018, 4, PW4 },
	{ "dma_registers_1", 0x05FE0020, 0x05FE0038, 4, PW4 },
	{ "dma_registers_2", 0x05FE0040, 0x05FE0058, 4, PW4 },
	{ "timers", 0x05FE0090, 0x05FE009C, 4, PW4 },
	{ "interrupt_registers", 0x05FE00A0, 0x05FE00AC, 4, PW4 },
	{ "status", 0x05FE00A4, 0x05FE00A5, 1, PR4 },
	{ NULL, 0, 0, 0, 0 }
};
static const u16 marks_scuirq[] = {
	0x41, 0x42, 0x43, 0x44,
	0x140, 0x141, 0x142, 0x143, 0x144, 0x145, 0x146, 0x147, 0x149, 0x14A, 0x14B, 0x14D, 0x150,
	0x240, 0x241, 0x242, 0x243, 0x244, 0x245, 0x246, 0x247, 0x248, 0x249, 0x24A, 0x24B, 0x24C, 0x24D,
	0x250, 0x251, 0x252, 0x253, 0x254, 0x255, 0x256, 0x257, 0x258, 0x259, 0x25A, 0x25B, 0x25C, 0x25D, 0x25E, 0x25F,
	0x340, 0x344, 0x348, 0x346, 0x34B, 0x34C, 0x357, 0x35E,
	0x841, 0x843, 0
};

//////////////////////////////////////////////////////////////////////////////
// p_scudsp: a DSP program loaded through its ports: it fetches 8 longs by DMA, adds them up and stores 8 by DMA

#define DSP 0x25FE0080u

static void dsp_start(prg *p)
{
	wr(p, 2, DSP, 0x8000);
	wr(p, 2, DSP, 0x18000);
	pause(p, 200);
	until(p, 2, DSP, 0x10000, 0, 60);
	pause(p, 60);
	rd(p, 2, DSP);
}

static void p_scudsp(void)
{
	static u32 code[48], data[8];
	prg *const p = &M;
	int i, n = 0, l;

	for (i = 0; i < 8; i++)
		data[i] = 0x00123457u * (u32)(i + 1);
	code[n++] = 0x80000000u | 6u << 26 | DATA >> 2;			/* MVI DATA,RA0 */
	code[n++] = 0x80000000u | 7u << 26 | (DATA + 0x200) >> 2;	/* MVI DATA + 200,WA0 */
	code[n++] = 0x1C00;						/* MOV 0,CT0 */
	code[n++] = 0xC0010008;						/* DMA D0,MC0,8 */
	code[n] = 0xD3400000u | (u32)n, n++;				/* JMP T0,here */
	code[n++] = 0;
	code[n++] = 0x00021C00;						/* CLR A  MOV 0,CT0 */
	for (i = 0; i < 9; i++)
		code[n++] = i == 0 ? 0x01C00000 : i == 8 ? 0x10040000 : 0x11C40000;	/* ADD  MOV MC0,P  MOV ALU,A */
	code[n++] = 0x1D00;						/* MOV 0,CT1 */
	code[n++] = 0x3109;						/* MOV ALL,MC1 */
	for (i = 1; i < 8; i++)
		code[n++] = 0x1100u | (u32)i * 0x11u;			/* MOV i * 11,MC1 */
	code[n++] = 0x1D00;
	code[n++] = 0xC0011108;						/* DMA MC1,D0,8 */
	code[n] = 0xD3400000u | (u32)n, n++;
	code[n++] = 0;
	code[n++] = 0xF8000000;						/* ENDI */

	begin(p, CODE);
	scu_vectors(p);
	li(p, 12, 0x100);
	line(p, 5, 0);
	go(p);
	mark(p, 0x51);
	wr(p, 2, DSP, 0x8000);			/* the address, then the program, as a game loads it: a loop on one port */
	room(p, 24);
	li(p, 1, DATA + 0x100);
	li(p, 2, DSP + 4);
	li(p, 4, (u32)n);
	l = label(p);
	here(p, l);
	w(p, 0x6016);				/* mov.l @R1+,R0 */
	w(p, SH_DT(4));
	br(p, SH_BFS, l);
	w(p, SH_MOVLS(0, 2));
	for (i = 0; i < 4; i++) {		/* the four banks of the data RAM */
		wr(p, 2, DSP + 8, 0x40u * (u32)i + 0x30);
		wr(p, 2, DSP + 12, 0x11110000u * (u32)(i + 1));
		wr(p, 2, DSP + 12, 0x5A5A5A5A);
		wr(p, 2, DSP + 8, 0x40u * (u32)i + 0x30);
		rd(p, 2, DSP + 12);
		rd(p, 2, DSP + 12);
	}
	mark(p, 0x52);
	wr(p, 2, IMS, 0xBFFF & ~0x20u);
	sr(p, 0);
	dsp_start(p);
	mark(p, 0x53);
	for (i = 0; i < 8; i++)
		rd(p, 2, DATA + 0x200 + 4u * (u32)i);
	wr(p, 2, DSP + 8, 0x40);
	rd(p, 2, DSP + 12);
	for (i = 0; i < 8; i++)			/* other data, to another place, ends without an interrupt */
		wr(p, 2, DATA + 4u * (u32)i, 0x80000001u - (u32)i);
	wr(p, 2, DSP, 0x8001);
	wr(p, 2, DSP + 4, 0x80000000u | 7u << 26 | (DATA + 0x300) >> 2);
	wr(p, 2, DSP, 0x8000u | (u32)(n - 1));
	wr(p, 2, DSP + 4, 0xF0000000);
	dsp_start(p);
	for (i = 0; i < 8; i++)
		rd(p, 2, DATA + 0x300 + 4u * (u32)i);
	mark(p, 0x54);
	stop(p);
	put(p);
	handlers(0, VBR);
	im_data(DATA, data, 8);
	im_data(DATA + 0x100, code, (u32)n);
	im_regs(0, CODE, 0xF0, VBR, STACK);
}

static const krprog_need need_scudsp[] = {
	{ "program_control", 0x05FE0080, 0x05FE0081, 1, PRW4 },
	{ "program_ram", 0x05FE0084, 0x05FE0085, 1, PW4 },
	{ "data_address", 0x05FE0088, 0x05FE0089, 1, PW4 },
	{ "data_ram", 0x05FE008C, 0x05FE008D, 1, PRW4 },
	{ NULL, 0, 0, 0, 0 }
};
static const u16 marks_scudsp[] = { 0x51, 0x52, 0x53, 0x54, 0x145, 0 };

//////////////////////////////////////////////////////////////////////////////
// p_smpc: every command (marks 3xx), the parallel ports, the slave started and stopped, the clock changed (an NMI)

static void intback(prg *p, u32 i0, u32 i1, int wait)
{
	int i;
	mark(p, 0x310);
	wr(p, 0, SMPC + 1, i0);
	wr(p, 0, SMPC + 3, i1);
	wr(p, 0, SMPC + 5, 0xF0);
	wr(p, 0, SMPC + 0x63, 1);
	wr(p, 0, SMPC + 0x1F, 0x10);
	pause(p, wait);
	rd(p, 0, SMPC + 0x61);
	rd(p, 0, SMPC + 0x63);
	for (i = 0; i < 32; i++)
		rd(p, 0, SMPC + 0x21 + 2u * (u32)i);
}

static void p_smpc(void)
{
	static const u8 th[6] = { 0x60, 0x20, 0x40, 0x00, 0x60, 0x7F };
	static const u32 entry[1] = { CODE2 }, sp[1] = { STACK2 };
	prg *p = &M;
	int i, j, l;

	begin(p, CODE);
	scu_vectors(p);
	li(p, 12, 0x100);
	line(p, 3, 0);
	go(p);
	mark(p, 0x61);
	for (i = 0; i < 7; i++) {			/* IREG */
		wr(p, 0, SMPC + 1 + 2u * (u32)i, 0x11u * (u32)(i + 1));
		rd(p, 0, SMPC + 1 + 2u * (u32)i);
	}
	rd(p, 1, SMPC + 0x60);				/* the other sizes, the even bytes */
	rd(p, 2, SMPC + 0x60);
	rd(p, 0, SMPC + 0x60);
	wr(p, 0, SMPC + 2, 0x55);
	wr(p, 1, SMPC + 4, 0x55);
	wr(p, 2, SMPC + 8, 0x55);
	for (i = 0; i < 2; i++) {			/* the parallel ports: PDR, DDR, IOSEL, EXLE */
		const u32 pdr = SMPC + 0x75 + 2u * (u32)i, ddr = SMPC + 0x79 + 2u * (u32)i;
		wr(p, 0, SMPC + 0x7D, 1u << i);
		for (j = 0; j < 6; j++) {
			wr(p, 0, ddr, j == 0 ? 0 : j == 4 ? 0x40 : 0x60);
			wr(p, 0, pdr, th[j]);
			rd(p, 0, pdr);
			rd(p, 0, ddr);
		}
	}
	wr(p, 0, SMPC + 0x7D, 0);
	wr(p, 0, SMPC + 0x7F, 0);
	mark(p, 0x62);
	wr(p, 2, IMS, 0xBFFF & ~0x80u);
	sr(p, 0);
	intback(p, 1, 0, 600);				/* the status only */
	intback(p, 1, 8, 600);				/* the status, then the pads: go on, break */
	wr(p, 0, SMPC + 1, 0x80);
	pause(p, 600);
	rd(p, 0, SMPC + 0x61);
	for (i = 0; i < 8; i++)
		rd(p, 0, SMPC + 0x21 + 2u * (u32)i);
	wr(p, 0, SMPC + 1, 0x40);
	rd(p, 0, SMPC + 0x61);
	intback(p, 0, 8, 2200);				/* the pads only */
	wr(p, 0, SMPC + 1, 0x40);
	mark(p, 0x63);
	for (i = 0; i < 4; i++)
		wr(p, 0, SMPC + 1 + 2u * (u32)i, 0x10u + (u32)i);
	smpc(p, 0x17, 100);				/* SETSMEM */
	smpc(p, 0x00, 100);				/* MSHON, CDON, CDOFF: accepted, no more */
	smpc(p, 0x08, 100);
	smpc(p, 0x09, 100);
	smpc(p, 0x19, 100);				/* RESENAB, RESDISA */
	smpc(p, 0x1A, 100);
	smpc(p, 0x06, 100);				/* SNDON, SNDOFF */
	smpc(p, 0x07, 100);
	li(p, 12, 0x200);
	smpc(p, 0x18, 100);				/* NMIREQ */
	mark(p, 0x64);
	sr(p, 0xF0);
	smpc(p, 0x02, 100);				/* SSHON: H-blank reaches the slave while the master holds it off */
	wr(p, 2, IMS, 0xBFFF & ~4u);
	pause(p, 900);
	wr(p, 2, IMS, 0xBFFF);
	wr(p, 2, IMS + 4, 0);
	smpc(p, 0x03, 100);				/* SSHOFF */
	smpc(p, 0x02, 200);
	mark(p, 0x65);
	li(p, 12, 0x400);
	smpc(p, 0x0E, 3400);				/* CKCHG352: an NMI, the slave off */
	smpc(p, 0x0D, 3400);				/* SYSRES: the core stops its sound thread for it, only a clock change starts it again */
	li(p, 12, 0x500);
	smpc(p, 0x0F, 3400);				/* CKCHG320 */
	mark(p, 0x66);
	stop(p);
	put(p);

	p = &S;
	begin(p, CODE2);
	li(p, 14, KRPROG_PORT);
	li(p, 12, 0x800);
	mark(p, 0x67);
	l = label(p);
	here(p, l);
	rd(p, 0, SMPC + 0x61);
	pause(p, 90);
	br(p, SH_BRA, l);
	w(p, SH_ADDI(1, 10));
	pool(p, 0);
	put(p);
	handlers(0, VBR);
	handlers(1, 0x06000400);			/* where SSHON sets the slave's VBR; its entry and stack pointer */
	im_data(0x06000250, entry, 1);
	im_data(0x060002AC, sp, 1);
	im_regs(0, CODE, 0xF0, VBR, STACK);
}

static const krprog_need need_smpc[] = {
	{ "ireg", 0x00100001, 0x0010000F, 2, PRW1 },
	{ "comreg", 0x0010001F, 0x00100020, 1, PW1 },
	{ "oreg", 0x00100021, 0x00100061, 2, PR1 },
	{ "sr_sf", 0x00100061, 0x00100065, 2, PR1 },
	{ "sf", 0x00100063, 0x00100064, 1, PW1 },
	{ "ports", 0x00100075, 0x0010007D, 2, PRW1 },
	{ "iosel_exle", 0x0010007D, 0x00100081, 2, PW1 },
	{ "other_sizes", 0x00100060, 0x00100061, 1, PR2 | PR4 },
	{ NULL, 0, 0, 0, 0 }
};
static const u16 marks_smpc[] = {
	0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x147, 0x300, 0x302, 0x303, 0x306, 0x307, 0x308, 0x309, 0x30D, 0x30E, 0x30F, 0x310,
	0x317, 0x318, 0x319, 0x31A, 0x20B, 0x40B, 0x50B, 0x841, 0
};

//////////////////////////////////////////////////////////////////////////////
// p_cd: the CD block's commands (marks 7xx) and data port on the recorder's own disc, its interrupt; the cartridge (CS0, CS1)

#define CDB 0x25890000u
#define CDPORT 0x25818000u

static void cd(prg *p, u32 c1, u32 c2, u32 c3, u32 c4)
{
	int i;
	mark(p, 0x700 | c1 >> 8);
	wr(p, 1, CDB + 8, 0xFFFE);		/* CMOK off */
	wr(p, 1, CDB + 0x18, c1);
	wr(p, 1, CDB + 0x1C, c2);
	wr(p, 1, CDB + 0x20, c3);
	wr(p, 1, CDB + 0x24, c4);
	until(p, 1, CDB + 8, 1, 1, 60);
	for (i = 0; i < 4; i++)
		rd(p, 1, CDB + 0x18 + 4u * (u32)i);
}

/* n reads of the data port in a loop */
static void cd_data(prg *p, int size, int n)
{
	int l;
	room(p, 24);
	li(p, 1, CDPORT);
	li(p, 4, (u32)n);
	l = label(p);
	here(p, l);
	w(p, 0x6010u | (unsigned)size);		/* mov @R1,R0 */
	w(p, SH_DT(4));
	br(p, SH_BFS, l);
	w(p, SH_ADD(0, 10));
}

static void p_cd(void)
{
	prg *const p = &M;
	int i;

	begin(p, CODE);
	scu_vectors(p);
	li(p, 12, 0x100);
	cd(p, 0x0401, 0, 0, 0x040F);		/* not recorded: initialise, 6 sectors into partition 0 */
	cd(p, 0x48FC, 0, 0, 0);
	cd(p, 0x6000, 0, 0, 0);
	cd(p, 0x3000, 0, 0, 0);
	wr(p, 1, CDB + 8, 0);
	cd(p, 0x1080, 150, 0x0080, 6);
	until(p, 1, CDB + 8, 0x10, 1, 2000);
	line(p, 5, 0);
	go(p);
	mark(p, 0x71);
	cd(p, 0x0000, 0, 0, 0);			/* status, hardware, TOC, session */
	cd(p, 0x0100, 0, 0, 0);
	cd(p, 0x0200, 0, 0, 0);
	cd_data(p, 1, 20);
	cd(p, 0x0600, 0, 0, 0);
	cd(p, 0x0300, 0, 0, 0);
	cd(p, 0x2000, 0, 0, 0);			/* subcode Q */
	cd_data(p, 1, 5);
	cd(p, 0x0600, 0, 0, 0);
	mark(p, 0x72);
	cd(p, 0x4000, 0x0096, 0x0200, 0x10);	/* the filters, set and read back */
	cd(p, 0x4100, 0, 0x0200, 0);
	cd(p, 0x4201, 0x0203, 0x0204, 0x0506);
	cd(p, 0x4300, 0, 0x0200, 0);
	cd(p, 0x4440, 0, 0x0200, 0);
	cd(p, 0x4500, 0, 0x0200, 0);
	cd(p, 0x4603, 0x0304, 0x0200, 0);
	cd(p, 0x4700, 0, 0x0200, 0);
	cd(p, 0x3200, 0, 0, 0);
	mark(p, 0x73);
	cd(p, 0x5000, 0, 0, 0);			/* the buffer */
	cd(p, 0x5100, 0, 0, 0);
	cd(p, 0x5200, 0, 0, 2);
	cd(p, 0x5300, 0, 0, 0);
	cd(p, 0x5400, 1, 0, 0);
	cd(p, 0x6100, 0, 0, 1);			/* a sector by words and longs, the next by the SCU's DMA, one read and deleted */
	cd_data(p, 1, 24);
	cd_data(p, 2, 24);
	cd(p, 0x0600, 0, 0, 0);
	cd(p, 0x6100, 1, 0, 1);
	wr(p, 2, IMS, 0xBFFF & ~0x800u);
	sr(p, 0);
	dma(p, 0, CDPORT, DATA + 0x400, 0x80, 2);
	pause(p, 300);
	sr(p, 0xF0);
	rd(p, 2, DATA + 0x47C);
	cd(p, 0x0600, 0, 0, 0);
	cd(p, 0x6300, 0, 0, 1);
	cd_data(p, 1, 8);
	cd_data(p, 2, 8);
	cd(p, 0x0600, 0, 0, 0);
	cd(p, 0x6200, 0, 0, 1);
	cd(p, 0x5100, 0, 0, 0);
	cd(p, 0x6100, 0, 0x0500, 1);		/* an empty partition: refused */
	mark(p, 0x74);
	wr(p, 1, CDB + 8, 0xFFFE);
	wr(p, 2, IMS, 0x3FFF);
	wr(p, 2, IMS + 8, 1);
	wr(p, 1, CDB + 0xC, 1);			/* HIRQMASK: the next command's end is an interrupt */
	rd(p, 1, CDB + 0xC);
	sr(p, 0);
	cd(p, 0x0100, 0, 0, 0);
	pause(p, 100);
	sr(p, 0xF0);
	wr(p, 1, CDB + 0xC, 0);
	for (i = 0; i < 5; i++)
		rd(p, 2, CDB + (i == 0 ? 8 : 0x14u + 4u * (u32)i));
	rd(p, 0, CDB + 9);
	wr(p, 0, CDB + 9, 0);
	wr(p, 2, CDB + 8, 0);
	mark(p, 0x75);
	ram(p, 0x24000000, 0x61626364);		/* CS1: the backup RAM cartridge, its id */
	rd(p, 0, 0x24FFFFFF);
	rd(p, 1, 0x24FFFFFE);
	rd(p, 2, 0x24FFFFFC);
	rd(p, 1, 0x22000000);			/* CS0 */
	rd(p, 2, 0x22000010);
	wr(p, 1, 0x22000000, 0);
	mark(p, 0x76);
	stop(p);
	put(p);
	handlers(0, VBR);
	im_regs(0, CODE, 0xF0, VBR, STACK);
}

static const krprog_need need_cd[] = {
	{ "hirq", 0x05890008, 0x05890009, 1, PRW2 },
	{ "hirqmask", 0x0589000C, 0x0589000D, 1, PRW2 },
	{ "cr1_to_4", 0x05890018, 0x05890028, 4, PRW2 | PR4 },
	{ "data_port", 0x05818000, 0x05818001, 1, PR2 | PR4 },
	NEED_RAM("cs1", 0x04000000),
	{ "cs1_id", 0x04FFFFFF, 0x05000000, 1, PR1 },
	{ "cs0", 0x02000000, 0x02000001, 1, PRW2 },
	{ NULL, 0, 0, 0, 0 }
};
static const u16 marks_cd[] = {
	0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x700, 0x701, 0x702, 0x703, 0x706, 0x720, 0x732, 0x740, 0x741, 0x742, 0x743, 0x744, 0x745,
	0x746, 0x747, 0x750, 0x751, 0x752, 0x753, 0x754, 0x761, 0x762, 0x763, 0x14B, 0x150, 0
};

//////////////////////////////////////////////////////////////////////////////

const krprog krprogs[] = {
	{ "p_vdp1", p_vdp1, need_vdp1, marks_vdp1, 0, 0, 0, "" },
	{ "p_vdp2", p_vdp2, need_vdp2, marks_vdp2, 0, 0, 20, "" },
	{ "p_scsp", p_scsp, need_scsp, marks_scsp, 2, 0, 0, "" },
	{ "p_scuirq", p_scuirq, need_scuirq, marks_scuirq, 60, 0x60, 20, "" },
	{ "p_scudsp", p_scudsp, need_scudsp, marks_scudsp, 1, 0x40, 0, "" },
	{ "p_smpc", p_smpc, need_smpc, marks_smpc, 7, 0, 4, "" },
	{ "p_cd", p_cd, need_cd, marks_cd, 2, 0x80, 0, "" },
};
const unsigned krprog_count = sizeof(krprogs) / sizeof(krprogs[0]);

int krprog_make(const krprog *p)
{
	u32 i;
	krprog_image_size = 0;
	broken = 0;
	memset(krprog_image, 0, sizeof(krprog_image));
	im32(KRPROG_MAGIC);
	for (i = 0; i < 1 + 2 * KRPROG_REGS; i++)
		im32(0);
	p->build();
	im32(0);
	return broken ? -1 : 0;
}

static u32 im_get(u32 at)
{
	return (u32)krprog_image[at] << 24 | (u32)krprog_image[at + 1] << 16 | (u32)krprog_image[at + 2] << 8 | krprog_image[at + 3];
}

void krprog_ram(u8 *high, u8 *low)
{
	u32 p = 8 + 8 * KRPROG_REGS, a;
	memset(high, 0, 0x100000);
	memset(low, 0, 0x100000);
	while (p + 8 <= krprog_image_size && (a = im_get(p)) != 0) {
		const u32 n = im_get(p + 4);
		u8 *const m = (a & 0x1FF00000) == 0x00200000 ? low : high;
		u32 i;
		for (p += 8, i = 0; i < n; i++)
			m[(a + i) & 0xFFFFF] = krprog_image[p++];
	}
}

int krprog_write_all(const char *dir)
{
	char path[600];
	unsigned i;
	int bad = 0;
	FILE *l, *f;

	snprintf(path, sizeof(path), "%s/list", dir);
	if (!(l = fopen(path, "w")))
		return 1;
	for (i = 0; i < krprog_count; i++) {
		snprintf(path, sizeof(path), "%s/%s.krpg", dir, krprogs[i].name);
		if (krprog_make(&krprogs[i]) != 0 || !(f = fopen(path, "wb"))) {
			printf("krppcu: image %s: does not assemble or cannot be written\n", krprogs[i].name);
			bad = 1;
			continue;
		}
		if (fwrite(krprog_image, 1, krprog_image_size, f) != krprog_image_size)
			bad = 1;
		if (fclose(f) != 0)
			bad = 1;
		fprintf(l, "%s %s\n", krprogs[i].name, krprogs[i].bench);
		printf("krppcu: image %s %u bytes\n", krprogs[i].name, (unsigned)krprog_image_size);
	}
	if (fclose(l) != 0)
		bad = 1;
	return bad;
}
