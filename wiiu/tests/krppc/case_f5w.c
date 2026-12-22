/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F5w: the F5 measurement (wiiu/measure/krwhy.h), why a block is compiled, before its numbers are used.
 *   1. the classifier alone: hand-made sequences of compiles, discards and flushes with the class each compile must get,
 *      the window (frames before `from` not counted), per-cause discard counts, the per-block record
 *   2. through the dispatcher (krblk.c's hooks, krppcu_loop.h): a loop whose CPU store changes the code of its next block,
 *      the same through the test device's DMA write, and between slices the three interpreter hooks (interrupt return
 *      placed, taken away, interrupt entry) written into that block's entry: each compile class must be the cause;
 *      these run with F5 off (krblk_revive 0); once more with it on, the same words come back revived (krwhy_revives) */
#include <stdio.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krwhy.h"
#include "krblk.h"

#if KR_MEASURE
int krblk_why_start(int from);

static void want(struct krppcu_res *r, const char *what, long got, long exp)
{
	r->n++;
	if (got != exp)
		krppcu_fail(r, "%s:got=%ld:want=%ld", what, got, exp);
}

/* 1 */
static void classifier(struct krppcu_res *r)
{
	static const uint32_t ent[3] = { 64, 256, 256 };
	krwhy_write w = { 0x06000014u, 2, 0x06000100u, KRW_W_CPU1 };
	if (krwhy_init(ent, 2) != 0) {
		krppcu_fail(r, "init");
		r->bad = 1;
		return;
	}
	/* frames 0, 1: outside the window, the state still kept */
	want(r, "first", krwhy_compiled(0, 2, 10, 14, 0x06000014u, 0), KRWC_FIRST);
	krwhy_discarded(0, 2, 10, 14, 0x06000014u, KRW_W_CPU1, &w);
	krwhy_frame();
	krwhy_frame();
	want(r, "window_empty", (long)krwhy_compiles(KRWC_FIRST) + krwhy_discards(KRW_W_CPU1), 0);
	/* from here counted */
	want(r, "after_write", krwhy_compiled(0, 2, 10, 14, 0x06000014u, 0), KRW_W_CPU1);
	want(r, "into_live", krwhy_compiled(0, 2, 12, 16, 0x06000018u, 0), KRWC_SPLIT | KRW_LIVE);
	want(r, "other_cpu_first", krwhy_compiled(1, 2, 10, 14, 0x06000014u, 0), KRWC_FIRST);
	krwhy_discarded(0, 2, 10, 16, 0x06000014u, KRW_H_INT, NULL);
	want(r, "hook_mid", krwhy_compiled(0, 2, 11, 13, 0x06000016u, 0), KRWC_SPLIT | KRW_H_INT);
	want(r, "split", krwhy_compiled(0, 2, 8, 12, 0x06000010u, 0), KRWC_SPLIT | KRW_H_INT);
	krwhy_discarded(0, 1, 30, 34, 0x00200040u, KRW_H_RETSET, NULL);
	want(r, "low_retset", krwhy_compiled(0, 1, 30, 33, 0x00200040u, 0), KRW_H_RETSET);
	krwhy_discarded(0, 1, 30, 33, 0x00200040u, KRW_H_RETCLR, NULL);
	want(r, "low_retclr", krwhy_compiled(0, 1, 30, 33, 0x00200040u, 0), KRW_H_RETCLR);
	krwhy_discarded(1, 0, 4, 6, 0x00000008u, KRW_MIRROR, NULL);
	want(r, "bios_mirror", krwhy_compiled(1, 0, 4, 6, 0x20000008u, 0), KRW_MIRROR);
	/* two overlapping blocks both removed by a hook: the outer one compiled again first covers the inner start, which is
	   still classed by what removed the block that started there */
	want(r, "outer_first", krwhy_compiled(0, 2, 50, 58, 0x06000064u, 0), KRWC_FIRST);
	want(r, "inner_live", krwhy_compiled(0, 2, 52, 56, 0x06000068u, 0), KRWC_SPLIT | KRW_LIVE);
	krwhy_discarded(0, 2, 50, 58, 0x06000064u, KRW_H_INT, NULL);
	krwhy_discarded(0, 2, 52, 56, 0x06000068u, KRW_H_INT, NULL);
	want(r, "outer_again", krwhy_compiled(0, 2, 50, 58, 0x06000064u, 0), KRW_H_INT);
	want(r, "inner_by_its_start", krwhy_compiled(0, 2, 52, 56, 0x06000068u, 0), KRW_H_INT);
	krwhy_flushed(KRW_F_CC);
	want(r, "after_flush", krwhy_compiled(0, 2, 50, 58, 0x06000064u, 0), KRW_F_CC);
	want(r, "after_flush_other_cpu", krwhy_compiled(1, 2, 10, 14, 0x06000014u, 0), KRW_F_CC);
	want(r, "never_seen", krwhy_compiled(1, 2, 100, 104, 0x060000C8u, 0), KRWC_FIRST);
	want(r, "evicted_dead_stays", (krwhy_discarded(0, 2, 40, 44, 0x06000050u, KRW_EVICT, NULL), krwhy_compiled(0, 2, 40, 41, 0x06000050u, 0)), KRW_EVICT);
	krwhy_frame();
	/* the window's sums */
	want(r, "n_first", krwhy_compiles(KRWC_FIRST), 3);
	want(r, "n_w_cpu1", krwhy_compiles(KRW_W_CPU1), 1);
	want(r, "n_split_live", krwhy_compiles(KRWC_SPLIT | KRW_LIVE), 2);
	want(r, "n_h_int", krwhy_compiles(KRW_H_INT), 2);
	want(r, "n_split_h_int", krwhy_compiles(KRWC_SPLIT | KRW_H_INT), 2);
	want(r, "n_f_cc", krwhy_compiles(KRW_F_CC), 2);
	want(r, "d_w_cpu1", krwhy_discards(KRW_W_CPU1), 0);	/* before the window */
	want(r, "d_h_int", krwhy_discards(KRW_H_INT), 3);
	want(r, "d_f_cc", krwhy_discards(KRW_F_CC), 1);
	want(r, "frames", krwhy_frames(), 1);
	want(r, "range", krwhy_compiled(0, 2, 300, 304, 0, 0), -1);	/* past the area */
	/* the same words again: as the last compile, as one of the last few, not after a flush */
	krwhy_compiled(0, 2, 60, 62, 0x06000078u, 111);
	krwhy_discarded(0, 2, 60, 62, 0x06000078u, KRW_H_INT, NULL);
	krwhy_compiled(0, 2, 60, 62, 0x06000078u, 111);	/* same as the last */
	krwhy_discarded(0, 2, 60, 62, 0x06000078u, KRW_W_CPU0, NULL);
	krwhy_compiled(0, 2, 60, 62, 0x06000078u, 222);	/* new words */
	krwhy_discarded(0, 2, 60, 62, 0x06000078u, KRW_W_CPU0, NULL);
	krwhy_compiled(0, 2, 60, 62, 0x06000078u, 111);	/* one of the last */
	krwhy_flushed(KRW_F_CC);
	krwhy_compiled(0, 2, 60, 62, 0x06000078u, 111);	/* its code is gone */
	want(r, "same_last_h_int", krwhy_same_last(KRW_H_INT), 1);
	want(r, "same_last_w_cpu0", krwhy_same_last(KRW_W_CPU0), 0);
	want(r, "same_any_w_cpu0", krwhy_same_any(KRW_W_CPU0), 1);
	want(r, "same_after_flush", krwhy_same_any(KRW_F_CC), 0);
	krwhy_free();
}

/* 2: the loop; mode 0: the CPU's store, 1: the device's DMA write; hooks between slices */
#define CODE 0x06030000u
#define NEXT 0x06030040u
static kla a;
static kl_run run;
static int hook_n[3];

static void hooks(kl_run *q, int core, int slice)
{
	static const int cause[3] = { KRW_H_RETSET, KRW_H_RETCLR, KRW_H_INT };
	const u32 idx = (NEXT >> 1) & (u32)krblk_interp.mask[6];
	opcode_func *e = &krblk_interp.code[0][6][idx];
	const opcode_func keep = *e;
	const int k = slice % 3;
	const u32 before = krwhy_discards(cause[k]);
	(void)q;
	if (core != KRPPCU_JIT || !keep || keep == krblk_interp.decode || keep == krblk_interp.out_of_int)
		return;
	*e = k == 0 ? krblk_interp.out_of_int : k == 1 ? krblk_interp.decode : (opcode_func)(void *)hooks;
	krblk_touch(0, 6, idx);
	*e = keep;
	hook_n[k] += (int)(krwhy_discards(cause[k]) - before);
}

static void loop(struct krppcu_res *r, int mode, int revive)
{
	const int wcause = mode ? KRW_W_DMA : KRW_W_CPU0;
	char what[64];
	int i;

	/* a store every fourth turn: the written entry is decode until it runs once (through the table), so the whole block
	   at NEXT is built and compiled again only on the turn after that; the next store discards it */
	kla_init(&a, CODE);
	kla_label(&a, 0);
	kla_w(&a, SH_MOV(14, 0));
	kla_w(&a, 0xC803);	/* tst #3,R0 */
	kla_br(&a, SH_BF, 2);
	if (mode)
		kla_w(&a, SH_MOVLS(7, 9));	/* the device's latch: NEXT */
	kla_w(&a, mode ? SH_MOVLS(1, 8) : SH_MOVWS(1, 7));	/* the word at NEXT: add #1,R4 again (a write all the same) */
	kla_label(&a, 2);
	kla_br(&a, SH_BRA, 1);
	kla_w(&a, SH_NOP);
	kla_org(&a, NEXT);
	kla_label(&a, 1);
	kla_w(&a, SH_ADDI(1, 4));
	kla_w(&a, SH_DT(14));
	kla_br(&a, SH_BF, 0);
	kla_w(&a, SH_SELF);
	if (kla_end(&a)) {
		krppcu_fail(r, "program");
		r->bad = 1;
		return;
	}
	kla_put(&a);
	kl_image();
	kl_start(&run, CODE, 0);
	run.m.regs.R[1] = 0x7401u;
	run.m.regs.R[7] = NEXT;
	run.m.regs.R[8] = KL_DEV + KL_DEV_DMAW;
	run.m.regs.R[9] = KL_DEV + KL_DEV_LATCH;
	run.m.regs.R[14] = 400;
	run.two = 0;
	run.slices = 48;
	for (i = 0; i < run.slices; i++)
		run.q[i] = 60;
	run.between = hooks;
	memset(hook_n, 0, sizeof(hook_n));
	if (krblk_why_start(0) != 0) {
		krppcu_fail(r, "start");
		r->bad = 1;
		return;
	}
	snprintf(what, sizeof(what), "f5w_mode%d%s", mode, revive ? "_f5" : "");
	krblk_revive = revive;
	kl_diff(r, &run, what);
	krblk_revive = 0;
	krwhy_frame();
	r->n++;
	if (revive) {	/* F5 on: the same words come back revived, counted as such, not compiled again */
		r->n++;
		if (krwhy_revives() < 20 || krwhy_compiles(wcause) > 2)
			krppcu_fail(r, "%s:revives=%u:compiles=%u", what, krwhy_revives(), krwhy_compiles(wcause));
		krppcu_note(r, "%s_revives=%u", what, krwhy_revives());
		krwhy_on = 0;
		krwhy_free();
		return;
	}
	/* the writes: every turn's store discards NEXT's block, compiled again from that cause */
	if (krwhy_discards(wcause) < 20 || krwhy_compiles(wcause) < 20)
		krppcu_fail(r, "%s:write:discards=%u:compiles=%u", what, krwhy_discards(wcause), krwhy_compiles(wcause));
	if (krwhy_compiles(mode ? KRW_W_CPU0 : KRW_W_DMA) || krwhy_compiles(KRW_W_CPU1))
		krppcu_fail(r, "%s:other_writer:cpu0=%u:dma=%u:cpu1=%u", what, krwhy_compiles(KRW_W_CPU0), krwhy_compiles(KRW_W_DMA),
			    krwhy_compiles(KRW_W_CPU1));
	/* the hooks: each kind discarded the live block and was counted as itself (and only as itself) */
	for (i = 0; i < 3; i++) {
		static const int cause[3] = { KRW_H_RETSET, KRW_H_RETCLR, KRW_H_INT };
		r->n++;
		if (hook_n[i] < 3 || krwhy_compiles(cause[i]) < 3)
			krppcu_fail(r, "%s:hook_%s:discards=%d:compiles=%u", what, krwhy_name(cause[i]), hook_n[i], krwhy_compiles(cause[i]));
	}
	krppcu_note(r, "%s_writes=%u_hooks=%d/%d/%d", what, krwhy_compiles(wcause), hook_n[0], hook_n[1], hook_n[2]);
	krwhy_on = 0;
	krwhy_free();
}

void krppcu_F5w(struct krppcu_res *r, uint32_t seed)
{
	(void)seed;
	classifier(r);
	kl_dev_on();
	{
		const int keep = krblk_revive;
		loop(r, 0, 0);
		loop(r, 1, 0);
		loop(r, 0, 1);
		krblk_revive = keep;
	}
	kl_dev_off();
}
#else
void krppcu_F5w(struct krppcu_res *r, uint32_t seed)
{
	(void)seed;
	r->skip = "KR_MEASURE=0: no F5 measurement";
}
#endif
