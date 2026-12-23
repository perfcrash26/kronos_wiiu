/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu runner: the case table (krppcu_cases.h), one result line per case, the summary (README.md). Output goes
 * through krppcu_sink only, so a console runner can send it elsewhere. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "krppcu.h"
#include "krppc_reg.h"

#define KRPPC_CASE(id, area, seed, flags) void krppcu_##id(struct krppcu_res *r, uint32_t s);
#include "krppcu_cases.h"
#undef KRPPC_CASE
#define KRPPC_CASE(id, area, seed, flags) { #id, #area, seed, flags, krppcu_##id },
const struct krppcu_case krppcu_cases[] = {
#include "krppcu_cases.h"
};
#undef KRPPC_CASE
const unsigned krppcu_ncases = sizeof(krppcu_cases) / sizeof(krppcu_cases[0]);

unsigned krppcu_scale = 1, krppcu_seeds = 3, krppcu_div = 1;
int krppcu_profile;
volatile unsigned krppcu_case_i, krppcu_case_n;
char krppcu_where[160];
volatile unsigned krppcu_progress;
void (*krppcu_sink)(const char *line);
void (*krppcu_case_start)(const char *id);

void krppcu_log(const char *fmt, ...)
{
	char line[600];
	va_list ap;
	int n = snprintf(line, sizeof(line), "krppcu: ");
	va_start(ap, fmt);
	vsnprintf(line + n, sizeof(line) - n, fmt, ap);
	va_end(ap);
	krppcu_progress++;
	if (krppcu_sink)
		krppcu_sink(line);
}

static void nospace(char *s)
{
	for (; *s; s++)
		if (*s == ' ')
			*s = '_';
}

/* the first failure is the case's first=; the first KRPPCU_SHOW are logged ("krppcu: FAIL ...") */
#define KRPPCU_SHOW 12
void krppcu_fail(struct krppcu_res *r, const char *fmt, ...)
{
	char buf[400];
	va_list ap;
	if (r->fails++ >= KRPPCU_SHOW)
		return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	nospace(buf);
	if (r->fails == 1)
		snprintf(r->first, sizeof(r->first), "%s", buf);
	krppcu_log("FAIL %s", buf);
}

void krppcu_note(struct krppcu_res *r, const char *fmt, ...)
{
	size_t n = strlen(r->note);
	va_list ap;
	if (n && n < sizeof(r->note) - 1)
		r->note[n++] = ' ';
	va_start(ap, fmt);
	vsnprintf(r->note + n, sizeof(r->note) - n, fmt, ap);
	va_end(ap);
}

// F4L's key (krppcu.h)

int krppcu_f4l = -1;

int krppcu_f4l_have(void)
{
	return &krppc_poll_loops != NULL && &krppc_poll_closed != NULL && &krppc_poll_limited != NULL;
}

int krppcu_f4l_modes(struct krppcu_res *r)
{
	if (krppcu_f4l == 0)
		return 1;
	if (krppcu_f4l_have())
		return krppcu_f4l == 1 ? 2 : 3;
	if (krppcu_f4l == 1) {
		r->skip = "no_F4L_yet:f4l=1_needs_krppc_poll_loops_(the_closed_form_is_not_written)";
		return 0;
	}
	krppcu_note(r, "f4l1=no_F4L_yet");
	return 1;
}

int krppcu_f4l_set(int on)
{
	int old;
	if (!krppcu_f4l_have())
		return 0;
	old = krppc_poll_loops;
	krppc_poll_loops = on;
	return old;
}

u64 krppcu_f4l_closed(void) { return krppcu_f4l_have() ? krppc_poll_closed : 0; }
u64 krppcu_f4l_limited(void) { return krppcu_f4l_have() ? krppc_poll_limited : 0; }

/* The console profile (krppcu_profile: the Wii U default, x86 -c). Order: F2d (the condition-register instructions on
 * the CPU itself), the cases no console has run (F2-F5, H4c-e, H14, H6a, P2), then those of console runs 1-3, U1c first.
 * Per case: seeds (0: krppcu_seeds, the console's 2) and a trials divisor (krppcu_n) that bring the whole run to about
 * 10 minutes on the console; krppcu_fast_init too (krppcu_env.c).
 * A cut keeps the case's coverage: the enumerated part (every word, kind, branch, scenario, exit, pool mode,
 * region, size) runs whole on one seed; only the random repeats inside it get fewer (README "Console"). */
const char krppcu_console_order[] = "F2d,F2a,F2b,F2c,F2e,F3a,F3b,F3c,F3d,F3e,F3f,F3g,F3h,F4a,F4b,F4c,F4d,F4La,F4Lb,F4Lc,F4Ld,F4Le,F4Lf,F5a,F5b,F5c,F5d,F5e,F5w,F5r,"
	"H4c,H4d,H4e,H14a,H14b,H6a,P2a,P2b,P3a,P3b,P3c,P3d,P3e,P3f,P3g,"
	"U1c,U6b,U6c,U6d,U6e,U7a,U7b,U7c,U7d,U7e,U7f,"
	"U0x,U1a,U1b,U1d,U1e,U1f,U10,U2i,U2j,H4a,H4b,U3a,U3b,U3c,U3d,U3e,U4a,U4b,U4c,U4d,"
	"H9a,H9b,H9c,H9d,H9e,U5a,U5b,U5c,U6a,U8,D1a,D1b,D1c,S2a,S2b,S2c,S2d,S2e,S2f";
static const struct { const char *id; unsigned seeds, div; } console_cut[] = {
	{ "F2d", 1, 1 },	/* 3000 sequences of 24 instructions */
	{ "F2a", 1, 1 },	/* every fallback word, 4 states */
	{ "F2b", 1, 3 },	/* 8 programs x 28 cycle counts, the 3 clocks in turn */
	{ "F2c", 1, 4 },
	{ "F2e", 1, 10 },	/* 40 loops */
	{ "F3a", 1, 6 },	/* every kind of return alone twice, 6 mixed programs */
	{ "F3b", 1, 1 },	/* 4 shapes x 40 depths, once */
	{ "F3c", 1, 6 },	/* 5 jumps x High / Low x one / two CPUs, once */
	{ "F3d", 1, 3 },	/* 8 writers x jmp / jsr x one / two CPUs, once */
	{ "F3e", 1, 6 },	/* 4 sources x 4 shapes, once */
	{ "F3f", 1, 1 },
	{ "F3g", 1, 4 },	/* 5 jumps x slot x CPU x entry x budget, twice */
	{ "F3h", 1, 1 },	/* 12 loops, the cache on and off */
	{ "F4a", 1, 3 },	/* every on-chip address and size, 4 states */
	{ "F4b", 1, 5 },	/* every on-chip address and size, 1 state (DMA starts 8) */
	{ "F4c", 1, 3 },	/* every SCU register and area, 2 states */
	{ "F4d", 1, 10 },	/* 12 poll loops, one / two CPUs */
	{ "F4La", 1, 1 },	/* 11 hand-made event lists */
	{ "F4Lb", 1, 4 },	/* 60 loop shapes */
	{ "F4Lc", 1, 4 },	/* 60 FTCSR polls */
	{ "F4Ld", 1, 3 },	/* 6 outside effects x 10 */
	{ "F4Le", 1, 2 },	/* 6 refusals x 10, each with its twin */
	{ "F4Lf", 1, 1 },	/* 4 own logs recorded and replayed, P3's logs */
	{ "F5a", 1, 5 },	/* 36 copies: 3 devices x routine / own block x 6 */
	{ "F5b", 1, 10 },	/* 8 store forms x 5 */
	{ "F5c", 1, 1 },	/* 4 pools x 4 ways, once */
	{ "F5d", 1, 15 },	/* 10 x 24 ranges */
	{ "F5e", 1, 3 },	/* 4 runs */
	{ "F5w", 1, 1 },	/* the classifier, two loops */
	{ "F5r", 1, 1 },	/* 7 scenarios, F5 on and off */
	{ "H4c", 1, 1 },	/* 1500 programs (the fuzzer has no divisor) */
	{ "H4d", 1, 1 },
	{ "H4e", 1, 1 },
	{ "H14a", 1, 1 },
	{ "H14b", 1, 12 },	/* 12 interrupt sources x 6 shapes, once */
	{ "H6a", 1, 10 },	/* 15 programs */
	{ "P2a", 1, 2 },	/* 4 logs */
	{ "P2b", 1, 2 },
	{ "P3a", 1, 1 }, { "P3b", 1, 1 }, { "P3c", 1, 1 }, { "P3d", 1, 1 }, { "P3e", 1, 1 }, { "P3f", 1, 1 }, { "P3g", 1, 1 },	/* one log each */
	{ "D1a", 1, 3 },	/* 2000 random programs */
	{ "D1b", 1, 1 },	/* the idle loop: 10 places x 5 positions x 5 near misses x 46 counts */
	{ "D1c", 1, 4 },	/* 10 jobs */
	{ "S2a", 1, 4 }, { "S2b", 1, 4 }, { "S2c", 1, 2 }, { "S2d", 1, 1 }, { "S2e", 1, 1 }, { "S2f", 1, 2 },	/* B9b-2 models */
	{ "U6a", 1, 6 },	/* 18 scenarios (sizes x targets x High / Low) x 1 run (x86: 6 runs x 3 seeds) */
	{ "U6b", 1, 3 },	/* 18 scenarios x 2 runs */
	{ "U6c", 1, 3 },	/* 36 scenarios (device, outside, thread writers) x 2 runs */
	{ "U6d", 1, 3 },	/* 32 scenarios x 2 runs */
	{ "U6e", 1, 4 },	/* 20 scenarios x 2 runs */
	{ "U7b", 1, 1 },	/* 16 rings */
	{ "U7c", 1, 2 },	/* 6 runs: every area (High, Low, BIOS) x one / two CPUs */
	{ "U7d", 1, 2 },	/* 6 rings (one in Low Work RAM) */
	{ "U7e", 1, 4 },	/* 6 pool configurations (24 / 64 blocks x reuse / evict) x 1 ring */
	{ "U7f", 1, 2 },	/* 6 rings */
	{ "U1a", 1, 2 },	/* every decoded word, 2 random states */
	{ "U1b", 1, 4 },	/* every decoded word, 1 edge state */
	{ "U1c", 1, 1 },	/* every slot word in all nine branches, once */
	{ "U1d", 1, 1 },	/* every undecoded word, 2 states */
	{ "U1e", 1, 1 },	/* every block-end word in all nine branches, once */
	{ "U1f", 1, 1 },	/* every memory slot word in all nine branches, once */
	{ "U10", 1, 10 },	/* all 512 mac words, 30 states */
	{ "U3a", 1, 4 },	/* the flag table (65536 words) whole; 150 block shapes, 75 long programs */
	{ "U3d", 1, 4 },	/* 200 calls into a block's middle */
	{ "U4b", 1, 1 },	/* every budget of 700 blocks */
	{ "H9d", 1, 5 },	/* 40 loads (both load variants) */
	{ "H9e", 1, 5 },	/* 40 loads inside a handler */
	{ "U5b", 1, 3 },	/* 8 loops (flag cleared / plain alternate) */
	{ "U5c", 1, 1 },	/* every form, once */
	{ "U3b", 1, 1 }, { "U3c", 1, 1 }, { "U3e", 1, 1 }, { "U4a", 1, 1 }, { "U4c", 1, 1 }, { "U4d", 1, 1 },	/* one seed */
	{ "H9a", 1, 1 }, { "H9b", 1, 1 }, { "H9c", 1, 1 },
};

static const struct krppcu_case *find_case(const char *id, size_t n)
{
	unsigned i;
	for (i = 0; i < krppcu_ncases; i++)
		if (strlen(krppcu_cases[i].id) == n && !strncmp(krppcu_cases[i].id, id, n))
			return &krppcu_cases[i];
	return NULL;
}

/* the cases to run, in order: the list's (unknown ids logged), else the registry's (KRPPCU_SLOW only with all) */
static unsigned pick(const char *only, int all, const struct krppcu_case **to)
{
	unsigned i, n = 0;
	if (!only || !*only) {
		for (i = 0; i < krppcu_ncases; i++)
			if (all || !(krppcu_cases[i].flags & KRPPCU_SLOW))
				to[n++] = &krppcu_cases[i];
		return n;
	}
	while (*only && n < 4 * krppcu_ncases) {
		const size_t len = strcspn(only, ",");
		const struct krppcu_case *c = find_case(only, len);
		if (c)
			to[n++] = c;
		else if (len)
			krppcu_log("unknown case %.*s", (int)len, only);
		only += len;
		if (*only == ',')
			only++;
	}
	return n;
}

static void profile_cut(const char *id, unsigned seeds)
{
	unsigned i;
	krppcu_seeds = seeds;
	krppcu_div = 1;
	if (!krppcu_profile)
		return;
	for (i = 0; i < sizeof(console_cut) / sizeof(console_cut[0]); i++)
		if (!strcmp(console_cut[i].id, id)) {
			if (console_cut[i].seeds)
				krppcu_seeds = console_cut[i].seeds;
			krppcu_div = console_cut[i].div ? console_cut[i].div : 1;
		}
}

int krppcu_run_all(const char *only, int all, const char *build)
{
	static const struct krppcu_case *to[256];
	const unsigned seeds = krppcu_seeds;
	unsigned i, n, np = 0, nf = 0, ns = 0;
	char line[1024];

	if ((!only || !*only) && krppcu_profile)
		only = krppcu_console_order;
	n = pick(only, all, to);
	krppcu_log("start build=%s cases=%u run=%u seeds=%u scale=%u profile=%s", build, krppcu_ncases, n, krppcu_seeds,
		   krppcu_scale, krppcu_profile ? "console" : "default");
	if (krppcu_env_init() != 0) {
		krppcu_sink("KRPPCU summary result=fail note=the_emulator_did_not_initialise");
		return 1;
	}
	krppcu_case_n = n;
	for (i = 0; i < n; i++) {
		const struct krppcu_case *c = to[i];
		struct krppcu_res r;
		const char *res;
		clock_t t0;
		memset(&r, 0, sizeof(r));
		krppcu_fast_init = 0;	/* between cases the whole Init: a case may write any table */
		krppcu_env_reset();
		krppcu_fast_init = krppcu_profile;
		profile_cut(c->id, seeds);
		snprintf(krppcu_where, sizeof(krppcu_where), "case=%s", c->id);
		krppcu_case_i = i + 1;
		if (krppcu_case_start)
			krppcu_case_start(c->id);
		t0 = clock();
#ifdef KRPPC_REGCHECK
		const u32 rc0 = krppc_rc_errors;	/* a scratch-register violation fails the case (krppc_reg.h) */
		c->run(&r, c->seed);
		if (krppc_rc_errors != rc0)
			krppcu_fail(&r, "regcheck violations=%u first=%s", (unsigned)(krppc_rc_errors - rc0), krppc_rc_first);
#else
		c->run(&r, c->seed);
#endif
		if (r.skip) {
			res = "skip";
			ns++;
		} else if (!r.bad && r.n > 0 && r.fails == 0) {
			res = "pass";
			np++;
		} else {
			res = "fail";
			nf++;
		}
		snprintf(line, sizeof(line), "KRPPCU case=%s area=%s seed=%u n=%llu fails=%llu first=%s result=%s ms=%ld note=%s",
			 c->id, c->area, (unsigned)c->seed, (unsigned long long)r.n, (unsigned long long)r.fails,
			 r.first[0] ? r.first : "-", res, (long)((clock() - t0) * 1000 / CLOCKS_PER_SEC),
			 r.skip ? r.skip : r.note[0] ? r.note : "-");
		if (krppcu_div != 1 || krppcu_seeds != seeds) {	/* the cut, after the note (the report reads note to the end) */
			size_t k = strlen(line);
			snprintf(line + k, sizeof(line) - k, " cut=seeds%u/div%u", krppcu_seeds, krppcu_div);
		}
		krppcu_sink(line);
	}
	krppcu_seeds = seeds;
	krppcu_div = 1;
	krppcu_case_i = 0;
	snprintf(line, sizeof(line), "KRPPCU summary build=%s cases=%u pass=%u fail=%u skip=%u result=%s", build,
		 np + nf + ns, np, nf, ns, nf ? "fail" : "pass");
	krppcu_sink(line);
	return (int)nf;
}
