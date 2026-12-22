/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H6a: the lockstep harness itself (wiiu/measure/krlock.h; on game states: wiiu/tools/krppc-lockstep.sh). Generated
 * any-register programs with interrupts raised from inside blocks run on core 12 writing a record per dispatcher entry
 * (with links: per chain of linked blocks), then on core 10 (the handlers) comparing: every record must be a state the
 * handlers pass through. Checks too that the harness sees a difference: a record changed by one bit must be reported at
 * its own place, in the block before it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu_gen.h"
#include "krppcu_loop.h"
#include "krlock.h"
#include "krppc.h"
#include "memory.h"

#if KR_MEASURE
#define REC_BYTES (8u << 20)
void SH2IntcSetIrl(SH2_struct *sh, u8 irl, u8 d);
static krg_prog P;
static krg_vec V;
static uint8_t *recs;
static void quiet(const char *s) { (void)s; }
static char line1[200];
static void puts_line(const char *s) { puts(s); }
static void keep_line(const char *s) { snprintf(line1, sizeof(line1), "%s", s); }

static int one_run(SH2Interface_struct *core, uint32_t size, int write, int links)
{
	SH2Interface_struct *const keep = SH2Core;
	int i, bad;
	SH2Core = core;
	krppcu_core_init();
	memset(&kl_device, 0, sizeof(kl_device));
	krppcu_mem_load(&V.pre0);
	krg_load(&P);
	memcpy(MSH2, &V.S, sizeof(V.S));
	krlock_mem(recs, size, write, links);
	for (i = 0; i < V.nslices; i++) {
		SH2Core->Exec(MSH2, V.slice[i]);
		if (V.irl[i])
			SH2IntcSetIrl(MSH2, V.irl[i], 0);
	}
	bad = krlock_report("H6a", keep_line);
	SH2Core = keep;
	return bad;
}

void krppcu_H6a(struct krppcu_res *r, uint32_t seed)
{
	SH2_struct keep;
	krppcu_rng g;
	krg_knobs k;
	unsigned s, t, planted = 0, seen = 0, records = 0;
	int i;

	if (!(recs = malloc(REC_BYTES))) {
		r->skip = "no_memory";
		return;
	}
	memcpy(&keep, MSH2, sizeof(keep));
	krlock_out = quiet;
	kl_dev_on();
	krg_default(&k);
	k.anyreg = k.irq = 1;
	k.tpairs = 8;
	k.fallbacks = 3;
	k.pressure = 2;
	k.devirq = 8;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(150); t++) {
			const u32 ps = (seed + s) * 1000003u + t;
			uint32_t used;
			if (krg_generate(&P, ps, &k) != 0)
				continue;
			krg_vec_init(&V, &P, &g, 1, 0);
			for (i = 0; i < V.nslices; i++)
				V.irl[i] = (krppcu_rnd(&g) & 3) == 0 ? (u8)(1 + krppcu_rnd(&g) % 15) : 0;
			snprintf(krppcu_where, sizeof(krppcu_where), "H6a prog_seed=%u write", (unsigned)ps);
			one_run(&SH2KronosPPC, REC_BYTES, 1, (int)(t & 1));
			used = krlock_used;
			records += used / sizeof(krlock_rec);
			snprintf(krppcu_where, sizeof(krppcu_where), "H6a prog_seed=%u read", (unsigned)ps);
			r->n++;
			if (one_run(&SH2KronosBlock, used, 0, 0))
				krppcu_fail(r, "prog_seed=%u links=%u %s", (unsigned)ps, t & 1,
					    krlock_diff ? krlock_text : "records_left_or_none");
			else if (t % 5 == 0 && used > 8 * sizeof(krlock_rec)) {
				/* one bit of one register of one record: found there */
				const uint32_t n = used / sizeof(krlock_rec), at = 1 + krppcu_rnd(&g) % (n - 1);
				char want[32];
				krlock_rec *e = (krlock_rec *)recs + at;
				e->r[krppcu_rnd(&g) & 15] ^= 1u << (krppcu_rnd(&g) & 31);
				planted++;
				snprintf(want, sizeof(want), "record=%u", (unsigned)at + 1);
				if (one_run(&SH2KronosBlock, used, 0, 0) && krlock_diff && strstr(krlock_text, want))
					seen++;
				else
					krppcu_fail(r, "prog_seed=%u planted_at=%u not_found:%s", (unsigned)ps, (unsigned)at,
						    krlock_text);
			}
		}
	}
	kl_dev_off();
	krlock_out = puts_line;
	free(recs);
	SH2Core->Init();
	memcpy(MSH2, &keep, sizeof(keep));
	krppcu_note(r, "records=%u planted=%u found=%u", records, planted, seen);
}

#else

void krppcu_H6a(struct krppcu_res *r, uint32_t seed)
{
	(void)seed;
	r->skip = "built_without_the_measurement";
}

#endif
