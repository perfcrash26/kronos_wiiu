/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U6: self-modifying code, dispatcher-level runs against the interpreter (krppcu_loop.h). A master loop runs a
 * target word T (add #k,R5: every new word changes the sum) while a writer puts a new word there; the next run must
 * execute the new word, as the interpreter does.
 *   U6a  the master itself writes (store 8 / 16 / 32 bits, High and Low Work RAM code): T in the running block, in
 *        another block on its page, in a block on the next page
 *   U6b  the slave writes (both CPUs, slices interleaved)
 *   U6c  writes through C: the master's store to the test device (a DMA write, both CPUs notified, the running
 *        block maybe discarded inside the call), a DMA write between slices, and the same from another thread
 *        (krppc_discarded queues, krppc_drain at the next dispatch)
 *   U6d  blocks crossing a page: T on the second page of a block; T the delay slot of an rts at the end of a page
 *        (the slot's own page holds no decoded entry: the run-time compare of the slot word has to catch it)
 *   U6e  T in a link target (a static jump into it is linked): written by the master, the slave, a DMA write and
 *        another thread; with linking on, the jump must be unlinked
 * Each case checks that its scenario happened (blocks discarded; links and unlinks with linking on). */
#include <stdio.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"

enum { W_SELF, W_SLAVE, W_DEV, W_OUTSIDE, W_THREAD, W_N };
static const char *const w_name[W_N] = { "self", "slave", "device", "outside", "thread" };
enum { T_SAME, T_PAGE, T_NEXT, T_CROSS, T_SLOT, T_LINKED, T_N };
static const char *const t_name[T_N] = { "same_block", "same_page", "next_page", "cross_page", "slot_next_page",
					 "linked" };
enum { L_LOOP, L_T, L_B, L_RET, L_S, L_D, L_SDONE };

struct scen { int writer, target, size, low; };

static u16 store_w(int size, int m, int n)
{
	return size == 1 ? SH_MOVBS(m, n) : size == 2 ? SH_MOVWS(m, n) : SH_MOVLS(m, n);
}

/* T: add #0,R5 (and add #1,R6 after it for 32-bit stores, 4-aligned) */
static void put_t(kla *a, int size)
{
	if (size == 4 && ((a->base + 2u * (u32)a->n) & 2))
		kla_w(a, SH_NOP);
	kla_label(a, L_T);
	kla_w(a, SH_ADDI(0, 5));
	if (size == 4)
		kla_w(a, SH_ADDI(1, 6));
}

/* the master's program at base; returns the address of T */
static u32 build_master(kla *a, const struct scen *sc)
{
	const u32 base = sc->low ? 0x00204000u : 0x06004000u;
	static const u32 bpos[T_N] = { 0, 0x80, 0x100, 0x1F0, 0x2F0, 0x100 };

	kla_init(a, base);
	kla_label(a, L_LOOP);
	if (sc->writer == W_SELF) {
		kla_w(a, SH_ADDI(1, 1));
		kla_w(a, store_w(sc->size, 1, 2));
	} else if (sc->writer == W_DEV) {
		kla_w(a, SH_MOVLS(2, 11));	/* latch = T */
		kla_w(a, SH_MOVLS(1, 12));	/* DMA write of R1 */
		kla_w(a, SH_ADDI(1, 1));
	}
	if (sc->target == T_SAME) {
		kla_w(a, SH_NOP);
		put_t(a, sc->size);
	} else if (sc->target == T_LINKED) {
		kla_br(a, SH_BRA, L_B);
		kla_w(a, SH_NOP);
		kla_label(a, L_RET);
	} else {
		kla_br(a, SH_BSR, L_B);
		kla_w(a, SH_NOP);
	}
	kla_w(a, SH_DT(8));
	kla_br(a, SH_BF, L_LOOP);
	kla_w(a, SH_SELF);
	kla_w(a, SH_NOP);
	if (sc->target == T_SAME)
		return kla_at(a, L_T);
	kla_org(a, base + bpos[sc->target]);
	kla_label(a, L_B);
	switch (sc->target) {
	case T_CROSS:   /* 0x1F0-0x1FE nops, the rest on the next page */
		kla_org(a, base + 0x200);
		kla_w(a, SH_ADDI(1, 4));
		put_t(a, sc->size);
		kla_w(a, SH_RTS);
		kla_w(a, SH_NOP);
		break;
	case T_SLOT:    /* rts at the page's last word, its slot T on the next page */
		kla_org(a, base + 0x2FE);
		kla_w(a, SH_RTS);
		put_t(a, sc->size);
		break;
	case T_LINKED:
		put_t(a, sc->size);
		kla_br(a, SH_BRA, L_RET);
		kla_w(a, SH_NOP);
		break;
	default:
		put_t(a, sc->size);
		kla_w(a, SH_RTS);
		kla_w(a, SH_NOP);
	}
	return kla_at(a, L_T);
}

/* the slave: R10 rounds of (a new word, a store, a delay of R9 dt rounds), then bra . */
static void build_slave(kla *a, const struct scen *sc)
{
	kla_init(a, sc->low ? 0x00206000u : 0x06006000u);
	kla_label(a, L_S);
	kla_w(a, SH_ADDI(1, 1));
	kla_w(a, store_w(sc->size, 1, 2));
	kla_w(a, SH_MOV(13, 9));
	kla_label(a, L_D);
	kla_w(a, SH_DT(9));
	kla_br(a, SH_BF, L_D);
	kla_w(a, SH_DT(10));
	kla_br(a, SH_BT, L_SDONE);
	kla_br(a, SH_BRA, L_S);
	kla_w(a, SH_NOP);
	kla_label(a, L_SDONE);
	kla_w(a, SH_SELF);
	kla_w(a, SH_NOP);
}

/* writes between slices (W_OUTSIDE, W_THREAD): a new word at T every other slice, the same on both cores */
struct outside { u32 t; int size; u32 v; };
static void *outside_write(void *p)
{
	const struct outside *o = (const struct outside *)p;
	if (o->size == 4)
		DMAMappedMemoryWriteLong(o->t, o->v);
	else
		DMAMappedMemoryWriteWord(o->t, (u16)o->v);
	return NULL;
}

static void between_write(kl_run *run, int core, int slice)
{
	const struct scen *sc = (const struct scen *)run->arg;
	struct outside o;
	(void)core;
	if ((slice & 1) || slice > 120)
		return;
	o.t = run->m.regs.R[2];
	o.size = sc->size;
	o.v = sc->size == 4 ? 0x75007600u | (u32)(slice & 0x7F) : 0x7500u | (u32)(slice & 0x7F);
	if (sc->writer == W_THREAD)
		kl_other_thread(outside_write, &o);
	else
		outside_write(&o);
}

static void scenario(struct krppcu_res *r, const struct scen *sc, krppcu_rng *g, unsigned trials)
{
	static kla m, s;
	static kl_run run;
	static struct scen keep;
	unsigned t;
	u32 tadr;
	char what[96];

	keep = *sc;
	tadr = build_master(&m, sc);
	build_slave(&s, sc);
	if (kla_end(&m) || kla_end(&s)) {
		krppcu_fail(r, "%s:%s program_out_of_range", w_name[sc->writer], t_name[sc->target]);
		r->bad = 1;
		return;
	}
	for (t = 0; t < krppcu_n(trials); t++) {
		memset(HighWram, 0, 0x100000);
		memset(LowWram, 0, 0x100000);
		kla_put(&m);
		if (sc->writer == W_SLAVE)
			kla_put(&s);
		kl_image();
		memset(&run, 0, sizeof(run));
		kl_start(&run, m.base, s.base);
		run.two = sc->writer == W_SLAVE;
		run.m.regs.R[1] = sc->size == 4 ? 0x75007601u : 0x7501u;
		run.m.regs.R[2] = tadr + (sc->size == 1);
		run.m.regs.R[8] = 30 + krppcu_rnd(g) % 70;
		run.m.regs.R[11] = KL_DEV + KL_DEV_LATCH;
		run.m.regs.R[12] = KL_DEV + (sc->size == 4 ? KL_DEV_DMAL : KL_DEV_DMAW);
		run.s.regs.R[1] = run.m.regs.R[1] + 0x40;
		run.s.regs.R[2] = run.m.regs.R[2];
		run.s.regs.R[10] = 40 + krppcu_rnd(g) % 40;
		run.s.regs.R[13] = 1 + krppcu_rnd(g) % 30;
		if (sc->writer == W_OUTSIDE || sc->writer == W_THREAD) {
			run.between = between_write;
			run.arg = &keep;
		}
		kl_quanta(&run, g, 60);
		snprintf(what, sizeof(what), "%s:%s:size=%d:%s:t=%u", w_name[sc->writer], t_name[sc->target], sc->size,
			 sc->low ? "lwram" : "hwram", t);
		if (kl_diff(r, &run, what))
			break;   /* one repro per scenario */
	}
}

/* the scenario happened: blocks discarded (and links unlinked when the build links) */
static void evidence(struct krppcu_res *r, int linked)
{
	if (!kl_sum.discarded) {
		krppcu_fail(r, "scenario_not_reached:no_block_discarded");
		r->bad = 1;
	}
	if (linked && kl_linking() && (!kl_sum.links || !kl_sum.unlinks)) {
		krppcu_fail(r, "scenario_not_reached:links=%llu_unlinks=%llu", (unsigned long long)kl_sum.links,
			    (unsigned long long)kl_sum.unlinks);
		r->bad = 1;
	}
	kl_tally_note(r);
}

static void run_set(struct krppcu_res *r, uint32_t seed, const int *writers, int nw, const int *targets, int nt,
		    unsigned sizes, int lows, unsigned trials)
{
	krppcu_rng g;
	unsigned s;
	int wi, ti, size, low;

	kl_dev_on();
	kl_tally_reset();
	kl_linking();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (wi = 0; wi < nw; wi++)
			for (ti = 0; ti < nt; ti++)
				for (size = 1; size <= 4; size <<= 1)
					for (low = 0; low <= lows; low++) {
						struct scen sc = { writers[wi], targets[ti], size, low };
						if (!(sizes & (unsigned)size) || (targets[ti] == T_SLOT && size == 4) ||
						    (writers[wi] >= W_DEV && size == 1))
							continue;
						scenario(r, &sc, &g, trials);
					}
	}
	kl_dev_off();
}

void krppcu_U6a(struct krppcu_res *r, uint32_t seed)
{
	static const int w[] = { W_SELF }, t[] = { T_SAME, T_PAGE, T_NEXT };
	run_set(r, seed, w, 1, t, 3, 7, 1, 6);
	evidence(r, 0);
}

void krppcu_U6b(struct krppcu_res *r, uint32_t seed)
{
	static const int w[] = { W_SLAVE }, t[] = { T_SAME, T_PAGE, T_NEXT };
	run_set(r, seed, w, 1, t, 3, 7, 1, 6);
	evidence(r, 0);
}

void krppcu_U6c(struct krppcu_res *r, uint32_t seed)
{
	static const int w[] = { W_DEV, W_OUTSIDE, W_THREAD }, t[] = { T_SAME, T_PAGE, T_NEXT };
	run_set(r, seed, w, 3, t, 3, 6, 1, 6);
	evidence(r, 0);
	if (!kl_sum.deferred) {
		krppcu_fail(r, "scenario_not_reached:no_discard_from_another_thread");
		r->bad = 1;
	}
}

void krppcu_U6d(struct krppcu_res *r, uint32_t seed)
{
	static const int w[] = { W_SELF, W_SLAVE, W_DEV, W_THREAD }, t[] = { T_CROSS, T_SLOT };
	run_set(r, seed, w, 4, t, 2, 7, 1, 6);
	evidence(r, 0);
}

void krppcu_U6e(struct krppcu_res *r, uint32_t seed)
{
	static const int w[] = { W_SELF, W_SLAVE, W_DEV, W_THREAD }, t[] = { T_LINKED };
	run_set(r, seed, w, 4, t, 1, 7, 1, 8);
	evidence(r, 1);
}
