/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* S2 (case_scsp.c): B9b-2, the sound frame beside a frame with SOUND_REQ unmasked (key scsppos, wiiu/core/scsp_pos.c,
 * wiiu/include/krsndpos.h). A model of both sides: sound RAM (64 KB), MCIPD and one other register; a sound frame of
 * 735 steps whose 68000 writes, copies (sound RAM or the other register into sound RAM), and SOUND_REQs (MCIPD bit 5) are
 * scripted per step; an SH-2 side that reads and writes sound RAM, writes MCIRE, reads MCIPD and writes the other
 * register at scripted decilines (263 x 18). Two references run each script:
 *   Kronos: the whole sound frame, then the CPU frame, requests before deciline 0;
 *   the contract (scsppos=3): the same, but each request at kr_sp_due(its step).
 * The module's path (scsppos=1) interleaves a simulated sound thread with core 1 under a schedule (fast, slow, mixed,
 * and in S2f a real thread) and must give the contract's results exactly: every read value, the final RAM and
 * registers, and each request's deciline. The contract against Kronos (the inexact part) is counted: requests moved,
 * mean and largest move in decilines.
 *   S2a  exact parts: the 68000 writes only granules it wrote before (no first writes): equal to the contract under
 *        every schedule; register writes other than MCIRE never logged; scsppos=3 equal too
 *   S2b  first writes: the 68000 writes fresh granules the SH-2 reads early; every frame with a read that differs from
 *        the contract has counted a miss; RAM at the end still equal; such frames occur (the case is exercised)
 *   S2c  limits: more writes than the log holds, more granules read than the list holds, more requests than the queue
 *        holds (those fall back, counted): still exact where the contract applies
 *   S2d  positions: kr_sp_due is the first deciline whose kr_sp_smax reaches the step, NTSC and PAL, every step
 *   S2e  the frame start's decisions (mode x deferrable x carry x cycles x scspsync), and mode 3 equal to the contract
 *   S2f  a real sound thread (YabThreadStart) and core 1 on this thread: equal to the contract (the step count / request
 *        order across cores: the barriers)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu.h"
#include "krsndpos.h"
#include "krfast.h"
#include "threads.h"

#define RAM_N 0x10000u
#define NSAMP 735u
#define NDEC (263u * 18u)
#define SND_LO 0x0000u		/* the 68000's area (granules it writes) */
#define SND_HI 0x0800u
#define SH_LO 0x4000u		/* the SH-2's own area */
#define SH_HI 0x4800u
#define MAX_SOPS 512
#define MAX_AOPS 4096
#define MAX_REQ 256

typedef struct { u8 ram[RAM_N]; u16 pd, reg1; } world;
enum { O_W1, O_W2, O_COPY, O_COPYREG, O_REQ };
typedef struct { u16 step; u8 kind; u32 a, b, v; } sop;
enum { A_R1, A_R2, A_R4, A_W1, A_W2, A_W4, A_MCIRE, A_REGRD, A_REG1W };
typedef struct { u16 d; u8 kind; u32 a, v; } aop;

typedef struct {
	sop s[MAX_SOPS];
	int ns;
	aop a[MAX_AOPS];
	int na;
} script;

/* what a run gives: read values in order, request decilines in order */
typedef struct {
	u32 rv[MAX_AOPS];
	int nr;
	u32 rq[MAX_REQ];
	int nq;
} trace;

/* ---- the model's memory ---- */
static u32 rd_w(const world *w, u32 a, int n)
{
	u32 v = 0;
	int i;
	for (i = 0; i < n; i++)
		v = (v << 8) | w->ram[(a + i) % RAM_N];
	return v;
}
static void wr_w(world *w, u32 a, int n, u32 v)
{
	int i;
	for (i = n - 1; i >= 0; i--, v >>= 8)
		w->ram[(a + i) % RAM_N] = (u8)v;
}

/* the sound side's op on a world (tag: also tag the module's ever bitmap, the sound side's hook) */
static int sop_run(world *w, const sop *o, int tag)
{
	switch (o->kind) {
	case O_W1: wr_w(w, o->a, 1, o->v); break;
	case O_W2: wr_w(w, o->a, 2, o->v); break;
	case O_COPY: wr_w(w, o->a, 1, rd_w(w, o->b, 1) + 1); break;
	case O_COPYREG: wr_w(w, o->a, 2, w->reg1); break;
	default: w->pd |= 0x20; return 1;	/* O_REQ: the 68000 sets MCIPD bit 5: a SOUND_REQ */
	}
	if (tag) {
		kr_sp_tag(o->a);
		kr_sp_tag(o->a + (o->kind == O_W1 || o->kind == O_COPY ? 0 : 1));
	}
	return 0;
}

/* ---- the references ---- */
/* due: 1 = the contract (scsppos=3), 0 = Kronos (requests before deciline 0) */
static void ref_frame(world *w, const script *sc, trace *t, int due)
{
	u32 stamps[MAX_REQ];
	int nst = 0, next = 0, ai = 0, i;
	u32 d;
	for (i = 0; i < sc->ns; i++)
		if (sop_run(w, &sc->s[i], 0) && nst < MAX_REQ)
			stamps[nst++] = sc->s[i].step;
	for (d = 0; d < NDEC; d++) {
		while (next < nst && (!due || kr_sp_due(stamps[next], NSAMP, NDEC) <= d)) {
			t->rq[t->nq++] = d;
			next++;
		}
		for (; ai < sc->na && sc->a[ai].d == d; ai++) {
			const aop *o = &sc->a[ai];
			switch (o->kind) {
			case A_R1: t->rv[t->nr++] = rd_w(w, o->a, 1); break;
			case A_R2: t->rv[t->nr++] = rd_w(w, o->a, 2); break;
			case A_R4: t->rv[t->nr++] = rd_w(w, o->a, 4); break;
			case A_W1: wr_w(w, o->a, 1, o->v); break;
			case A_W2: wr_w(w, o->a, 2, o->v); break;
			case A_W4: wr_w(w, o->a, 4, o->v); break;
			case A_MCIRE: w->pd &= (u16)~o->v; break;
			case A_REGRD: t->rv[t->nr++] = w->pd; break;
			default: w->reg1 = (u16)o->v; break;
			}
		}
	}
	for (; next < nst; next++)
		t->rq[t->nq++] = NDEC;
}

/* ---- the module's path, the sound thread simulated ---- */
static world *nw;			/* the world the module's ops act on */
static trace *nt;
static const script *nsc;
static u32 cur_d;
static int snd_step, snd_op;		/* the simulated sound thread (S2f: a real one) */
static volatile int snd_done;
static void (*sound_end)(void);		/* core 1 waits for the sound frame's end (simulated: runs its steps) */
static int rt_on;			/* S2f: the sound thread is real */
static void rt_start(void);
static int ovl;
static int sched_mode;			/* 0 fast, 1 slow, 2 mixed */
static krppcu_rng sg;
static unsigned fallback_reqs;		/* requests the queue did not hold (S2c) */
static int other_reg_logged;

static void snd_step1(void)
{
	if (snd_done)
		return;
	for (; snd_op < nsc->ns && nsc->s[snd_op].step == snd_step; snd_op++)
		if (sop_run(nw, &nsc->s[snd_op], 1) && !kr_sp_sound_req())
			fallback_reqs++;	/* the core: P1's deferral or at once; the cases count them */
	kr_sp_sample_done();
	if (++snd_step == (int)NSAMP) {
		kr_sp_frame_done();
		snd_done = 1;
	}
}
static void snd_advance(void)
{
	unsigned n;
	switch (sched_mode) {
	case 0: n = 40 + krppcu_rnd(&sg) % 160; break;
	case 1: n = (krppcu_rnd(&sg) % 16) == 0; break;
	default: n = krppcu_rnd(&sg) % 8; break;
	}
	while (n-- && !snd_done)
		snd_step1();
}
static void t_deliver(void) { nt->rq[nt->nq++] = cur_d; }
static void t_apply(const kr_sp_ent *e)
{
	const u32 a = e->a & 0xFFFF;
	switch (e->kind) {
	case KR_SPW_B: wr_w(nw, a, 1, e->v); break;
	case KR_SPW_W: wr_w(nw, a, 2, e->v); break;
	case KR_SPW_L: wr_w(nw, a, 4, e->v); break;
	default: nw->pd &= (u16)~e->v; break;	/* MCIRE, word */
	}
}
static void t_idle(unsigned spins) { (void)spins; snd_step1(); }

static void sim_end(void)
{
	while (!snd_done)
		snd_step1();
}
static void n_sync(int at_end)
{
	sound_end();
	ovl = 0;
	kr_sp_synced(at_end);
}

static void n_access(const aop *o)
{
	const u32 bus = 0x05A00000u | o->a;
	static const int sz[] = { 1, 2, 4, 1, 2, 4 };
	switch (o->kind) {
	case A_R1: case A_R2: case A_R4:
		if (ovl && !kr_sp_read(bus, sz[o->kind]))
			n_sync(0);
		nt->rv[nt->nr++] = rd_w(nw, o->a, sz[o->kind]);
		break;
	case A_W1: case A_W2: case A_W4:
		if (ovl) {
			if (kr_sp_write(NULL, NULL, o->kind - A_W1, bus, o->v))
				break;
			n_sync(0);
		}
		wr_w(nw, o->a, sz[o->kind], o->v);
		break;
	case A_MCIRE:
		if (ovl) {
			if (kr_sp_write(NULL, NULL, KR_SPW_RW, 0x05B0042Eu, o->v))
				break;
			n_sync(0);
		}
		nw->pd &= (u16)~o->v;
		break;
	case A_REGRD:
		if (ovl)
			n_sync(0);
		nt->rv[nt->nr++] = nw->pd;
		break;
	default:	/* another register (here 0x410): must never wait in the log */
		if (ovl) {
			if (kr_sp_write(NULL, NULL, KR_SPW_RW, 0x05B00410u, o->v))
				other_reg_logged++;
			if (kr_sp_write(NULL, NULL, KR_SPW_RB, 0x05B0042Cu, o->v))
				other_reg_logged++;	/* MCIPD (raises a request at once): never logged either */
			n_sync(0);
		}
		nw->reg1 = (u16)o->v;
		break;
	}
}

/* one frame on the module's path; mode 1 (overlap) or 3 (the sound frame first) */
static void mod_frame(world *w, const script *sc, trace *t, int mode)
{
	int ai = 0;
	nw = w;
	nt = t;
	nsc = sc;
	snd_step = snd_op = 0;
	snd_done = 0;
	kr_scsp_pos = mode;
	ovl = kr_sp_frame_start(0, (u64)NSAMP * 256, 0);
	if (rt_on)
		rt_start();	/* the real sound thread runs the frame from here */
	if (!ovl)	/* mode 3: Kronos's wait at the start */
		sound_end();
	for (cur_d = 0; cur_d < NDEC; cur_d++) {
		if (ovl && !rt_on)
			snd_advance();
		kr_sp_pos(cur_d, NDEC);
		for (; ai < sc->na && sc->a[ai].d == cur_d; ai++) {
			if (ovl && !rt_on && (krppcu_rnd(&sg) & 3) == 0)
				snd_advance();
			n_access(&sc->a[ai]);
		}
	}
	cur_d = NDEC;
	if (ovl)
		n_sync(1);
	kr_sp_frame_end();
}

/* ---- scripts ---- */
typedef struct {
	int first_writes;	/* the 68000 also writes fresh granules in the SH-2's area (S2b) */
	int many_writes, many_reads, many_reqs;	/* S2c */
} gen_opt;

static int cmp_sop(const void *x, const void *y) { return (int)((const sop *)x)->step - (int)((const sop *)y)->step; }
static int cmp_aop(const void *x, const void *y) { return (int)((const aop *)x)->d - (int)((const aop *)y)->d; }

static u32 sh_addr(krppcu_rng *g, int n)
{
	return (SH_LO + krppcu_rnd(g) % (SH_HI - SH_LO)) & ~(u32)(n - 1);
}

static void gen_script(script *sc, krppcu_rng *g, const gen_opt *opt)
{
	int i, nreq = opt->many_reqs ? 80 + krppcu_rnd(g) % 20 : (int)(krppcu_rnd(g) % 3);
	int nw68 = 20 + krppcu_rnd(g) % 60;
	sc->ns = 0;
	for (i = 0; i < nw68 && sc->ns < MAX_SOPS; i++) {
		sop *o = &sc->s[sc->ns++];
		const u32 r = krppcu_rnd(g) % 10;
		o->step = (u16)(krppcu_rnd(g) % NSAMP);
		o->a = SND_LO + krppcu_rnd(g) % (SND_HI - SND_LO);
		o->v = krppcu_rnd(g);
		o->kind = r < 4 ? O_W1 : r < 7 ? O_W2 : r < 9 ? O_COPY : O_COPYREG;
		if (o->kind == O_W2 || o->kind == O_COPYREG)
			o->a &= ~1u;
		o->b = (krppcu_rnd(g) & 1) ? sh_addr(g, 1) : SND_LO + krppcu_rnd(g) % (SND_HI - SND_LO);
		if (opt->first_writes && (krppcu_rnd(g) % 3) == 0) {
			o->kind = O_W1;
			o->a = sh_addr(g, 1);
		}
	}
	for (i = 0; i < nreq && sc->ns < MAX_SOPS; i++) {
		sop *o = &sc->s[sc->ns++];
		o->step = (u16)(krppcu_rnd(g) % NSAMP);
		o->kind = O_REQ;
	}
	qsort(sc->s, sc->ns, sizeof(sop), cmp_sop);	/* not stable: both sides run the sorted script */
	sc->na = 0;
	{
		const int nacc = opt->many_writes ? 3000 : opt->many_reads ? 2400 : 60 + (int)(krppcu_rnd(g) % 200);
		u32 lastw = ~0u;
		for (i = 0; i < nacc && sc->na < MAX_AOPS; i++) {
			aop *o = &sc->a[sc->na++];
			u32 r = krppcu_rnd(g) % 100;
			o->d = (u16)(krppcu_rnd(g) % NDEC);
			o->v = krppcu_rnd(g);
			if (opt->many_writes)
				r = 30 + r % 40;	/* writes */
			else if (opt->many_reads)
				r = r % 30;		/* reads */
			if (r < 30) {
				o->kind = (u8)(A_R1 + r % 3);
				o->a = (opt->many_reads || (krppcu_rnd(g) % 4)) ? sh_addr(g, 1 << (r % 3))
					: (SND_LO + krppcu_rnd(g) % (SND_HI - SND_LO)) & ~(u32)((1 << (r % 3)) - 1);
				if (opt->many_reads)
					o->a = (SH_LO + 16 * (u32)i) % RAM_N;
			} else if (r < 70) {
				o->kind = (u8)(A_W1 + r % 3);
				o->a = (krppcu_rnd(g) % 8) ? sh_addr(g, 1 << (r % 3))
					: (SND_LO + krppcu_rnd(g) % (SND_HI - SND_LO)) & ~(u32)((1 << (r % 3)) - 1);
				if (lastw != ~0u && krppcu_rnd(g) % 4 == 0)	/* the same bytes again: the log's order shows */
					o->a = lastw & ~(u32)((1 << (r % 3)) - 1);
				lastw = o->a;
			} else if (r < 90) {
				o->kind = A_MCIRE;
				o->v &= 0x7FF;
			} else if (r < 96) {
				o->kind = A_REGRD;
			} else {
				o->kind = A_REG1W;
			}
		}
		qsort(sc->a, sc->na, sizeof(aop), cmp_aop);
	}
}

/* ---- comparing ---- */
static int trace_cmp(const trace *a, const trace *b, char *why, size_t n)
{
	int i;
	if (a->nr != b->nr) { snprintf(why, n, "reads=%d/%d", a->nr, b->nr); return 1; }
	for (i = 0; i < a->nr; i++)
		if (a->rv[i] != b->rv[i]) { snprintf(why, n, "read#%d=%x/%x", i, a->rv[i], b->rv[i]); return 1; }
	if (a->nq != b->nq) { snprintf(why, n, "reqs=%d/%d", a->nq, b->nq); return 1; }
	for (i = 0; i < a->nq; i++)
		if (a->rq[i] != b->rq[i]) { snprintf(why, n, "req#%d_dec=%u/%u", i, a->rq[i], b->rq[i]); return 1; }
	return 0;
}
static int world_cmp(const world *a, const world *b, char *why, size_t n)
{
	u32 i;
	if (a->pd != b->pd || a->reg1 != b->reg1) { snprintf(why, n, "regs_pd=%x/%x_reg1=%x/%x", a->pd, b->pd, a->reg1, b->reg1); return 1; }
	for (i = 0; i < RAM_N; i++)
		if (a->ram[i] != b->ram[i]) { snprintf(why, n, "ram[%x]=%x/%x", i, a->ram[i], b->ram[i]); return 1; }
	return 0;
}

/* ---- the case's environment: the module's ops and switches, put back after ---- */
typedef struct { kr_sp_ops_t ops; int pos, sync; unsigned miss; } saved_env;
static void env_enter(saved_env *s)
{
	static const kr_sp_ops_t t_ops = { t_deliver, t_apply, t_idle };
	s->ops = kr_sp_ops;
	s->pos = kr_scsp_pos;
	s->sync = kr_scsp_sync;
	s->miss = kr_scsp_miss;
	kr_sp_ops = t_ops;
	kr_scsp_sync = 1;
	kr_sp_reset_run();
	sound_end = sim_end;
	rt_on = 0;
}
static void env_leave(const saved_env *s)
{
	kr_sp_ops = s->ops;
	kr_scsp_pos = s->pos;
	kr_scsp_sync = s->sync;
	kr_scsp_miss = s->miss;
	kr_sp_reset_run();
}

static void pretag_snd_area(void)
{
	u32 a;
	for (a = SND_LO; a < SND_HI; a += 16)
		kr_sp_tag(a);
}

static world w_ref, w_con, w_mod;
static trace t_ref, t_con, t_mod;
static script sc_buf;

/* move stats of the contract against Kronos */
typedef struct { u64 moved, dec_sum, dec_max, reqs; } move_st;
static void move_count(move_st *m, const trace *kr, const trace *con)
{
	int i;
	for (i = 0; i < con->nq && i < kr->nq; i++) {
		const u32 dd = con->rq[i] - kr->rq[i];
		m->reqs++;
		if (dd) {
			m->moved++;
			m->dec_sum += dd;
			if (dd > m->dec_max)
				m->dec_max = dd;
		}
	}
}

/* trials of `frames` frames; returns frames compared. mode 1 under the three schedules, then mode 3 */
static unsigned run_trials(struct krppcu_res *r, uint32_t seed, unsigned trials, const gen_opt *opt, move_st *mv,
			   unsigned *miss_frames, unsigned *diff_frames)
{
	enum { FRAMES = 4 };
	static script scs[FRAMES];
	krppcu_rng g;
	unsigned t, compared = 0;
	char why[160];
	krppcu_rng_seed(&g, seed);
	for (t = 0; t < trials; t++) {
		int f, mode, sm;
		for (f = 0; f < FRAMES; f++)
			gen_script(&scs[f], &g, opt);
		/* the references */
		memset(&w_ref, 0, sizeof(w_ref));
		memset(&w_con, 0, sizeof(w_con));
		for (f = 0; f < FRAMES; f++) {
			static trace tk, tc;
			tk.nr = tk.nq = tc.nr = tc.nq = 0;
			ref_frame(&w_ref, &scs[f], &tk, 0);
			ref_frame(&w_con, &scs[f], &tc, 1);
			if (mv)
				move_count(mv, &tk, &tc);
		}
		for (mode = 1; mode <= 3; mode += 2)
			for (sm = 0; sm < (mode == 1 ? 3 : 1); sm++) {
				saved_env se;
				env_enter(&se);
				if (!opt->first_writes)
					pretag_snd_area();
				krppcu_rng_seed(&sg, seed * 977u + t * 31u + (u32)sm);
				sched_mode = sm;
				memset(&w_mod, 0, sizeof(w_mod));
				memset(&w_con, 0, sizeof(w_con));
				for (f = 0; f < FRAMES; f++) {
					unsigned miss0 = kr_sp_st.miss;
					t_con.nr = t_con.nq = t_mod.nr = t_mod.nq = 0;
					snprintf(krppcu_where, sizeof(krppcu_where), "S2 seed=%u trial=%u frame=%d mode=%d sched=%d", seed, t, f, mode, sm);
					ref_frame(&w_con, &scs[f], &t_con, 1);
					mod_frame(&w_mod, &scs[f], &t_mod, mode);
					compared++;
					if (other_reg_logged) {
						krppcu_fail(r, "trial=%u_frame=%d_mode=%d:a_register_other_than_MCIRE_was_logged", t, f, mode);
						other_reg_logged = 0;
					}
					if (trace_cmp(&t_con, &t_mod, why, sizeof(why))) {
						if (opt->first_writes) {
							if (diff_frames)
								(*diff_frames)++;
							if (kr_sp_st.miss == miss0)
								krppcu_fail(r, "trial=%u_frame=%d_sched=%d:differs_without_a_miss:%s", t, f, sm, why);
							/* a missed read leaves the frame's later reads open to differ: re-align the worlds */
							memcpy(&w_mod, &w_con, sizeof(w_mod));
						} else
							krppcu_fail(r, "trial=%u_frame=%d_mode=%d_sched=%d:%s", t, f, mode, sm, why);
					} else if (world_cmp(&w_con, &w_mod, why, sizeof(why)))
						krppcu_fail(r, "trial=%u_frame=%d_mode=%d_sched=%d:end:%s", t, f, mode, sm, why);
					if (miss_frames && kr_sp_st.miss != miss0)
						(*miss_frames)++;
				}
				if (!opt->first_writes && kr_sp_st.miss)
					krppcu_fail(r, "trial=%u_mode=%d_sched=%d:misses=%u_without_first_writes", t, mode, sm, kr_sp_st.miss);
				if (opt->many_writes && mode == 1 && !kr_sp_st.logfull)
					krppcu_fail(r, "trial=%u:log_never_full", t);
				env_leave(&se);
			}
	}
	return compared;
}

void krppcu_S2a(struct krppcu_res *r, uint32_t seed)
{
	const gen_opt opt = { 0, 0, 0, 0 };
	move_st mv = { 0, 0, 0, 0 };
	r->n = run_trials(r, seed, krppcu_n(60), &opt, &mv, NULL, NULL);
	krppcu_note(r, "requests=%llu moved=%llu mean_dec=%.0f max_dec=%llu (of %u)", (unsigned long long)mv.reqs,
		    (unsigned long long)mv.moved, mv.moved ? (double)mv.dec_sum / mv.moved : 0.0, (unsigned long long)mv.dec_max, NDEC);
}

void krppcu_S2b(struct krppcu_res *r, uint32_t seed)
{
	const gen_opt opt = { 1, 0, 0, 0 };
	unsigned miss_frames = 0, diff_frames = 0;
	r->n = run_trials(r, seed, krppcu_n(60), &opt, NULL, &miss_frames, &diff_frames);
	if (!diff_frames)
		krppcu_fail(r, "no_frame_differed:the_case_did_not_exercise_first_writes");
	krppcu_note(r, "frames_with_a_miss=%u frames_that_differed=%u", miss_frames, diff_frames);
}

void krppcu_S2c(struct krppcu_res *r, uint32_t seed)
{
	gen_opt w = { 0, 1, 0, 0 }, rd = { 0, 0, 1, 0 }, rq = { 0, 0, 0, 1 };
	unsigned n;
	n = run_trials(r, seed, krppcu_n(4), &w, NULL, NULL, NULL);
	n += run_trials(r, seed + 1, krppcu_n(4), &rd, NULL, NULL, NULL);
	{	/* more requests than the queue holds: the extra ones are counted, and the held ones still come in order */
		saved_env se;
		krppcu_rng g;
		static script sc;
		krppcu_rng_seed(&g, seed + 2);
		gen_script(&sc, &g, &rq);
		env_enter(&se);
		pretag_snd_area();
		fallback_reqs = 0;
		sched_mode = 2;
		memset(&w_mod, 0, sizeof(w_mod));
		t_mod.nr = t_mod.nq = 0;
		mod_frame(&w_mod, &sc, &t_mod, 1);
		{
			int i, nreq = 0;
			for (i = 0; i < sc.ns; i++)
				nreq += sc.s[i].kind == O_REQ;
			if (t_mod.nq != KR_SP_REQ_MAX || (int)fallback_reqs != nreq - KR_SP_REQ_MAX ||
			    kr_sp_st.overflow != fallback_reqs)
				krppcu_fail(r, "queue:held=%d_fallback=%u_overflow=%u_of=%d", t_mod.nq, fallback_reqs, kr_sp_st.overflow, nreq);
			for (i = 1; i < t_mod.nq; i++)
				if (t_mod.rq[i] < t_mod.rq[i - 1])
					krppcu_fail(r, "queue:out_of_order_at_%d", i);
		}
		env_leave(&se);
		n++;
	}
	r->n = n;
}

void krppcu_S2d(struct krppcu_res *r, uint32_t seed)
{
	static const u32 fmt[2][2] = { { 735, 263 * 18 }, { 882, 313 * 18 } };
	int k;
	(void)seed;
	for (k = 0; k < 2; k++) {
		const u32 ns = fmt[k][0], nd = fmt[k][1];
		u32 s, d = 0;
		for (s = 0; s < ns; s++) {
			const u32 due = kr_sp_due(s, ns, nd);
			while (kr_sp_smax(d, ns, nd) < s)
				d++;
			r->n++;
			if (due != d || (due > 0 && kr_sp_smax(due - 1, ns, nd) >= s) || due >= nd)
				krppcu_fail(r, "fmt=%d_s=%u:due=%u_first_dec=%u", k, s, due, d);
		}
		if (kr_sp_due(0, ns, nd) != 0 || kr_sp_smax(nd - 1, ns, nd) != ns - 1)
			krppcu_fail(r, "fmt=%d:ends", k);
	}
}

void krppcu_S2e(struct krppcu_res *r, uint32_t seed)
{
	saved_env se;
	int mode, defer, carry, aligned, sync;
	(void)seed;
	env_enter(&se);
	for (mode = 0; mode <= 3; mode++)
		for (defer = 0; defer <= 1; defer++)
			for (carry = 0; carry <= 1; carry++)
				for (aligned = 0; aligned <= 1; aligned++)
					for (sync = 0; sync <= 1; sync++) {
						const u64 cyc = aligned ? (u64)NSAMP * 256 : (u64)NSAMP * 256 + 7;
						const int pos_ok = sync && mode && !defer && !carry && aligned && mode != KR_SP_P1ACC;
						const int want_ret = pos_ok && mode == KR_SP_ON;
						const int want_req = pos_ok;
						const int want_acc = (pos_ok && mode == KR_SP_ON) || (sync && defer && mode == KR_SP_P1ACC);
						int ret;
						kr_scsp_pos = mode;
						kr_scsp_sync = sync;
						ret = kr_sp_frame_start(defer, cyc, carry);
						r->n++;
						if (ret != want_ret || !!kr_sp_req_on != want_req || !!kr_sp_acc_on != want_acc)
							krppcu_fail(r, "mode=%d_defer=%d_carry=%d_aligned=%d_sync=%d:ret=%d_req=%d_acc=%d", mode,
								    defer, carry, aligned, sync, ret, kr_sp_req_on, kr_sp_acc_on);
						kr_sp_frame_end();
						if (kr_sp_req_on || kr_sp_acc_on)
							krppcu_fail(r, "frame_end_left_the_mode_on");
					}
	env_leave(&se);
}

/* ---- S2f: a real sound thread ---- */
static volatile int rt_go, rt_fin, rt_quit;
static volatile unsigned rt_jit;
static void *rt_sound(void *arg)
{
	krppcu_rng jg;
	(void)arg;
	krppcu_rng_seed(&jg, 4242);
	for (;;) {
		while (!rt_go && !rt_quit)
			YabThreadYield();
		if (rt_quit)
			break;
		rt_go = 0;
		while (!snd_done) {
			unsigned spin = krppcu_rnd(&jg) % 64;
			while (spin--)
				rt_jit++;	/* an uneven pace */
			snd_step1();
		}
		__sync_synchronize();
		rt_fin = 1;
	}
	return NULL;
}
static void rt_start(void)
{
	rt_fin = 0;
	__sync_synchronize();
	rt_go = 1;
}
static void rt_end(void)
{
	while (!rt_fin)
		YabThreadYield();
	__sync_synchronize();
}
static void rt_idle(unsigned spins) { (void)spins; YabThreadYield(); }

void krppcu_S2f(struct krppcu_res *r, uint32_t seed)
{
	static const kr_sp_ops_t rt_ops = { t_deliver, t_apply, rt_idle };
	const gen_opt opt = { 0, 0, 0, 0 };
	saved_env se;
	krppcu_rng g;
	unsigned f, frames = krppcu_n(120);
	char why[160];
	krppcu_rng_seed(&g, seed);
	env_enter(&se);
	kr_sp_ops = rt_ops;
	pretag_snd_area();
	memset(&w_mod, 0, sizeof(w_mod));
	memset(&w_con, 0, sizeof(w_con));
	rt_go = rt_fin = rt_quit = 0;
	snd_done = 1;
	if (YabThreadStart(YAB_THREAD_GDBSTUBCLIENT, rt_sound, NULL) != 0) {
		r->skip = "no_thread";
		env_leave(&se);
		return;
	}
	rt_on = 1;
	sound_end = rt_end;
	for (f = 0; f < frames; f++) {
		gen_script(&sc_buf, &g, &opt);
		t_con.nr = t_con.nq = t_mod.nr = t_mod.nq = 0;
		snprintf(krppcu_where, sizeof(krppcu_where), "S2f seed=%u frame=%u", seed, f);
		ref_frame(&w_con, &sc_buf, &t_con, 1);
		mod_frame(&w_mod, &sc_buf, &t_mod, KR_SP_ON);
		r->n++;
		if (trace_cmp(&t_con, &t_mod, why, sizeof(why)) || world_cmp(&w_con, &w_mod, why, sizeof(why)))
			krppcu_fail(r, "frame=%u:%s", f, why);
	}
	rt_quit = 1;
	YabThreadWait(YAB_THREAD_GDBSTUBCLIENT);
	krppcu_note(r, "position_waits=%u clean_reads=%u logged=%u misses=%u", kr_sp_st.posw, kr_sp_st.clean, kr_sp_st.logged,
		    kr_sp_st.miss);
	if (kr_sp_st.miss)
		krppcu_fail(r, "misses=%u", kr_sp_st.miss);
	env_leave(&se);
}
