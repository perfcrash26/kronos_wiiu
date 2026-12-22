/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H14: interrupt timing. The interpreter takes an interrupt raised inside a slice through a hook (decodeInt) planted
 * two bytes after the instruction that raised it (sh2int.c SH2KronosNotifyInterrupt), moved on until 13 cycles have
 * passed, or at the next slice; the JIT must leave its block there and take it at the same instruction. Every handler
 * entry logs the stacked PC and SR and the cycle count to the test device (krppcu_loop.h KL_DEV_LOG); the logs of both
 * runs are compared entry by entry, then the contexts and memory (kl_diff).
 *   H14a  generated programs that raise interrupts anywhere (case_fuzz.c)
 *   H14b  every interrupt source the SH-2 core has x program shapes: the raising instruction at a random place of the
 *         body, or a timer due at a random cycle; slices are SH2Exec (FRT, WDT and DMAC progress at the slice ends) */
#include <stdio.h>
#include <string.h>
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"

enum { S_IRL_ST, S_IRL_LD, S_NMI, S_OTHER, S_OCIA, S_OVI, S_WDT, S_DMAC, S_DIVU, S_UNMASK, S_TIER, S_ICI, S_N };
static const char *const src_name[S_N] = { "irl_store", "irl_load", "nmi", "other_cpu", "frt_ocia", "frt_ovi", "wdt",
					   "dmac", "divu", "ldc_unmask", "tier_write", "ici" };
enum { P_RING, P_COUNT, P_LONG, P_SLEEP, P_CALL, P_SLOT, P_N };

#define CODE_M 0x06004000u
#define CODE_S 0x06006000u
#define HANDLER 0x06005000u
#define VECTORS 0x06000000u	/* kl_start's VBR */

/* R0-R7 data, R8 / R9 High / Low data, R10 the raising load's address, R11 0xFFFFFE00, R12 the level, R13 KL_DEV */
static const u16 body[] = {
	0x7001, 0x312C, 0x6203, 0x4300, 0x4521, 0x2438, 0x3506, 0x6682, 0x2872, 0x6091, 0x2921, 0x5785, 0x1863, 0x0337,
	0x061A, 0x070A, 0x0012, 0x431A, 0x343F, 0x241C, 0x0029, 0x325E, 0x4424, 0x2519, 0x0002,
	0x5292, 0x1951, 0xE57F, 0x8805, 0x3724, 0x200E, 0x6789,
};

static void body_w(kla *a, krppcu_rng *g, int n)
{
	while (n--)
		kla_w(a, body[krppcu_rnd(g) % (sizeof(body) / 2)]);
}

/* the raising instruction(s) of source s; 1 when the source is in the code (else a timer) */
static int raise_w(kla *a, int s)
{
	switch (s) {
	case S_IRL_ST: kla_w(a, 0x1DC4); return 1;	/* mov.l R12,@(0x10,R13) */
	case S_IRL_LD: kla_w(a, 0x60A2); return 1;	/* mov.l @R10,R0 */
	case S_NMI: kla_w(a, 0x1DC6); return 1;
	case S_OTHER: kla_w(a, 0x1DC5); return 1;
	case S_DMAC:	/* the channel set up in the context: CHCR0 = a long transfer, IE, DE (R10 = its address, R12 = value) */
		kla_w(a, SH_MOVLS(12, 10));
		return 1;
	case S_DIVU:	/* DVDNT with DVSR 0: OVF (R10 = DVDNT's address) */
		kla_w(a, SH_MOVLS(12, 10));
		return 1;
	case S_UNMASK:	/* raised while SR.I is 15, then ldc R7,SR ... (R12 = level, R7 rebuilt) */
		kla_w(a, 0xE7F0);		/* mov #-16,R7 */
		kla_w(a, 0x677C);		/* extu.b R7,R7: 0xF0 */
		kla_w(a, 0x470E);		/* ldc R7,SR: masked */
		kla_w(a, 0x1DC4);		/* raised: nothing (not above the mask) */
		kla_w(a, 0xE700);
		kla_w(a, 0x7001);
		kla_w(a, 0x470E);		/* ldc R7,SR: taken from here */
		return 1;
	case S_TIER:	/* the flag set in the context; TIER OCIAE off, then on */
		kla_w(a, 0xE001);
		kla_w(a, 0x80B0);		/* mov.b R0,@(0,R11) with R11 = TIER's address */
		kla_w(a, 0xE008);
		kla_w(a, 0x80B0);
		return 1;
	case S_ICI:	/* input capture on the other CPU: mov.w R0,@R10 (SINIT / MINIT) */
		kla_w(a, SH_MOVWS(0, 10));
		return 1;
	default:
		return 0;
	}
}

static int program(kla *a, krppcu_rng *g, int s, int shape)
{
	const int cnt = shape == P_LONG ? 4 : 12;
	int i;
	kla_w(a, SH_MOVI(cnt, 14));
	kla_label(a, 0);
	switch (shape) {
	case P_RING:	/* three linked blocks */
		body_w(a, g, (int)(krppcu_rnd(g) % 8));
		raise_w(a, s);
		body_w(a, g, (int)(krppcu_rnd(g) % 8));
		kla_br(a, SH_BRA, 1);
		body_w(a, g, 1);
		kla_w(a, SH_NOP);
		kla_label(a, 1);
		body_w(a, g, 1 + (int)(krppcu_rnd(g) % 8));
		kla_br(a, SH_BRA, 2);
		kla_w(a, SH_NOP);
		kla_label(a, 2);
		break;
	case P_COUNT:	/* one block that jumps to itself */
		body_w(a, g, (int)(krppcu_rnd(g) % 12));
		raise_w(a, s);
		body_w(a, g, (int)(krppcu_rnd(g) % 12));
		break;
	case P_LONG:	/* more than two blocks' length */
		i = (int)(krppcu_rnd(g) % 80);
		body_w(a, g, i);
		raise_w(a, s);
		body_w(a, g, 80 - i);
		break;
	case P_SLEEP:
		body_w(a, g, (int)(krppcu_rnd(g) % 4));
		raise_w(a, s);
		body_w(a, g, (int)(krppcu_rnd(g) % 3));
		kla_w(a, 0x001B);
		body_w(a, g, (int)(krppcu_rnd(g) % 4));
		break;
	case P_CALL:
		kla_br(a, SH_BSR, 4);
		body_w(a, g, 1);
		body_w(a, g, (int)(krppcu_rnd(g) % 4));
		break;
	case P_SLOT:	/* the raise in a slot (one-word sources) */
		body_w(a, g, (int)(krppcu_rnd(g) % 4));
		if (s == S_UNMASK || s == S_TIER || !raise_w(a, s)) {
			raise_w(a, s);
			kla_br(a, SH_BRA, 3);
			kla_w(a, SH_NOP);
		} else {	/* swap: the branch first, the raise as its slot */
			const u16 w = a->w[--a->n];
			kla_br(a, (u16)((krppcu_rnd(g) & 1) ? SH_BRA : (krppcu_rnd(g) & 1) ? SH_BTS : SH_BFS), 3);
			kla_w(a, w);
		}
		body_w(a, g, (int)(krppcu_rnd(g) % 3));
		kla_label(a, 3);
		body_w(a, g, 1 + (int)(krppcu_rnd(g) % 3));
		break;
	}
	kla_w(a, SH_DT(14));
	kla_br(a, SH_BF, 0);
	kla_w(a, SH_SELF);
	kla_w(a, SH_NOP);
	kla_label(a, 4);	/* P_CALL's subroutine */
	body_w(a, g, (int)(krppcu_rnd(g) % 6));
	raise_w(a, s);
	body_w(a, g, (int)(krppcu_rnd(g) % 6));
	kla_w(a, SH_RTS);
	body_w(a, g, 1);
	return kla_end(a);
}

static void handler(kla *a, int s)
{
	kla_w(a, 0x2F06); kla_w(a, 0x2F16); kla_w(a, 0x2F26);	/* push R0 R1 R2 */
	kla_w(a, 0xE121); kla_w(a, 0x4128); kla_w(a, 0x4118);	/* R1 = KL_DEV */
	kla_w(a, 0x50F3); kla_w(a, 0x1107);			/* the stacked PC to the log */
	kla_w(a, 0x50F4); kla_w(a, 0x1107);			/* the stacked SR */
	kla_w(a, 0xE2FE); kla_w(a, 0x4218);			/* R2 = 0xFFFFFE00 */
	switch (s) {						/* the source's flag off */
	case S_OCIA: case S_TIER: case S_ICI:
		kla_w(a, 0x7210);
		kla_w(a, 0x8421); kla_w(a, 0xE001); kla_w(a, 0x8021);	/* FTCSR read, = 1 (CCLRA) */
		break;
	case S_OVI:
		kla_w(a, 0x7210);
		kla_w(a, 0x8421); kla_w(a, 0xE000); kla_w(a, 0x8021);
		kla_w(a, 0xE0FF); kla_w(a, 0x8022); kla_w(a, 0xE0E8); kla_w(a, 0x8023);	/* FRC = 0xFFE8 */
		break;
	case S_WDT:
		kla_w(a, 0x7240); kla_w(a, 0x7240);		/* WTCSR = 0xA520: interval, enabled, phi / 2 */
		kla_w(a, 0xE0A5); kla_w(a, 0x4018); kla_w(a, 0x7020); kla_w(a, 0x2201);
		break;
	case S_DMAC:						/* CHCR0 read, 0; TCR0 = 8 again */
		kla_w(a, 0xE28C);
		kla_w(a, 0x6022); kla_w(a, 0xE000); kla_w(a, 0x2202); kla_w(a, 0xE288); kla_w(a, 0xE008); kla_w(a, 0x2202);
		break;
	case S_DIVU:						/* DVCR = 2 */
		kla_w(a, 0xE2FF); kla_w(a, 0x4218); kla_w(a, 0x7208); kla_w(a, 0xE002); kla_w(a, 0x2202);
		break;
	}
	kla_w(a, 0x62F6); kla_w(a, 0x61F6);			/* pop R2 R1 */
	kla_w(a, 0x60F6);
	kla_w(a, 0x002B); kla_w(a, SH_NOP);
	kla_end(a);
}

static void regs(SH2_struct *c, krppcu_rng *g, int s, int lvl)
{
	int i;
	for (i = 0; i < 8; i++)
		c->regs.R[i] = krppcu_rnd(g);
	c->regs.R[8] = 0x060F0000u + (c->isslave ? 0x100 : 0);
	c->regs.R[9] = 0x002F0000u + (c->isslave ? 0x100 : 0);
	c->regs.R[10] = KL_DEV + KL_DEV_RIRL + 4 * lvl;
	c->regs.R[11] = 0xFFFFFE10u;
	c->regs.R[12] = (u32)lvl;
	c->regs.R[13] = KL_DEV;
	c->regs.SR.all = (krppcu_rnd(g) % 4 == 0 ? 0x50 : 0) | (krppcu_rnd(g) & 0x303);
	c->onchip.ICR = 0;
	c->onchip.IPRA = (u16)(lvl << 12 | lvl << 8 | lvl << 4);
	c->onchip.IPRB = (u16)(lvl << 8);
	c->onchip.VCRC = 0x6465;
	c->onchip.VCRD = 0x6600;
	c->onchip.VCRWDT = 0x6700;
	c->onchip.VCRDMA0 = 0x68;
	c->onchip.VCRDIV = 0x69;
	c->onchip.TIER = 1;
	c->onchip.FTCSR = c->onchip.FTCSRM = 0;
	c->onchip.FRC.all = 0;
	c->onchip.OCRA = c->onchip.OCRB = 0xFFFF;
	c->onchip.TOCR = 0;
	c->onchip.DMAOR = 0;
	c->onchip.CHCR0 = c->onchip.CHCR1 = 0;
	c->onchip.DVCR = 0;
	c->onchip.WTCSR = 0;
	c->wdt.isenable = 0;
	c->frc.shift = 3;
	c->frc.leftover = 0;
	c->frtcycles = c->wdtcycles = c->divcycles = 0;
	c->intc.irl = c->intc.nmi = 0;
	c->intPriority = 0;
	switch (s) {
	case S_OCIA:
		c->onchip.TIER = 9;
		c->onchip.FTCSR = 1;
		c->onchip.OCRA = (u16)(1 + krppcu_rnd(g) % 40);
		break;
	case S_OVI:
		c->onchip.TIER = 3;
		c->onchip.FRC.all = (u16)(0xFFFFu - krppcu_rnd(g) % 40);
		break;
	case S_WDT:
		c->wdt.isenable = 0x20;
		c->wdt.isinterval = 0x40;
		c->wdt.shift = 1;
		c->wdt.leftover = 0;
		c->onchip.WTCSR = 0x20;
		c->onchip.WTCNT = (u8)(0xFF - krppcu_rnd(g) % 60);
		break;
	case S_DMAC:
		c->onchip.DMAOR = 1;
		c->onchip.SAR0 = 0x060F0200u;
		c->onchip.DAR0 = 0x060F0300u;
		c->onchip.TCR0 = 1 + krppcu_rnd(g) % 60;
		c->dma_ch0.copy_clock = 0;
		c->regs.R[10] = 0xFFFFFF8Cu;
		c->regs.R[12] = 0x5000u | (krppcu_rnd(g) % 4) << 10 | 5;	/* both up, any size, IE, DE */
		break;
	case S_DIVU:
		c->onchip.DVCR = 2;
		c->onchip.DVSR = 0;
		c->regs.R[10] = 0xFFFFFF04u;
		break;
	case S_TIER:
		c->onchip.FTCSR = 9;
		c->onchip.OCRA = 1;
		break;
	case S_ICI:
		c->onchip.TIER = 0x81;
		c->regs.R[10] = c->isslave ? 0x21810000u : 0x21010000u;
		break;
	}
}

void krppcu_H14b(struct krppcu_res *r, uint32_t seed)
{
	static kl_run run;
	static kla a, b, h;
	krppcu_rng g;
	unsigned s, t, n[S_N];
	char what[64];
	int i;

	memset(n, 0, sizeof(n));
	kl_dev_on();
	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(S_N * P_N * 12); t++) {
			const int src = (int)(t % S_N), shape = (int)(t / S_N % P_N), lvl = 1 + (int)(krppcu_rnd(&g) % 15);
			krppcu_mem_fill(&g);
			kla_init(&a, CODE_M);
			kla_init(&b, CODE_S);
			kla_init(&h, HANDLER);
			handler(&h, src);
			memset(&run, 0, sizeof(run));
			run.two = src == S_OTHER || src == S_ICI || (krppcu_rnd(&g) & 3) == 0;
			run.full = 1;
			if (program(&a, &g, src, shape) || program(&b, &g, src, (int)(krppcu_rnd(&g) % P_N))) {
				r->bad = 1;
				krppcu_log("H14b src=%s shape=%d: not assembled", src_name[src], shape);
				continue;
			}
			kla_put(&a);
			kla_put(&b);
			kla_put(&h);
			for (i = 4; i < 0x80; i++)
				T2WriteLong(HighWram, (VECTORS & 0xFFFFF) + 4 * i, HANDLER);
			memset(&kl_device, 0, sizeof(kl_device));
			kl_image();
			kl_start(&run, CODE_M, CODE_S);
			regs(&run.m, &g, src, lvl);
			regs(&run.s, &g, src, 1 + (int)(krppcu_rnd(&g) % 15));
			kl_quanta(&run, &g, 12 + (int)(krppcu_rnd(&g) % 30));
			snprintf(what, sizeof(what), "H14b_src=%s_shape=%d_trial=%u", src_name[src], shape, t);
			kl_diff(r, &run, what);
			n[src] += kl_device.nlog / 2;
		}
	}
	kl_dev_off();
	for (i = 0; i < S_N; i++) {
		krppcu_note(r, "%s=%u", src_name[i], n[i]);
		if (!n[i])
			r->bad = 1;
	}
}
