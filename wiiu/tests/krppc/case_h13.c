/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H13: the codegen golden. Every image the code generator commits (krppc_sim_commit_hook: the PowerPC words before any
 * link patches them, and the simulator tag, instruction kind and profile meta of each word) is hashed, per part and per
 * unit, and compared with h13_golden.h (checked in). A change of the emitted code anywhere in these parts fails the
 * case and names the first differing unit:
 *   stubs        the shared stubs (emitted once at the first compile)
 *   single       every word 0000-FFFF as a one-instruction block (branches with a nop slot); unit = instruction kind
 *   slot         every word in the delay slot of bra, bsr, bt/s, bf/s, jmp, jsr, braf, bsrf, rts; unit = branch x kind
 *   fuzz_blocks  200 fixed krppcu_gen programs (H4's mix), krppcu_exec_blocks on the JIT; unit = program
 *   fuzz_disp    500 more through the dispatcher (SH2Core->Exec: block cache, links, count loops); unit = program
 *   alt          200 dispatcher programs with jitmac=0 jitbus=0 jitloop=0 jitjc=0 f4l=0 (the other emission paths)
 *   meas_single, meas_fuzz   (KR_MEASURE builds) single + 200 dispatcher programs with the profiler (krprof_on 3:
 *                exits, marker, guest count), block hotness (krhot_on) and the ledger (krl_on) on
 * Each block compiles from a code area emptied before it (sweeps) or before each program (fuzz parts: the context, the
 * pool and the code area as krppcu_env_init left them), and the simulator's function table cut back to the stubs'
 * functions (C functions are numbered in the order of first use), so a unit's hash does not depend on the units before
 * it or on the cases run earlier. Sizes are fixed (-s / -x do not change them). x86 only (the simulator's addresses).
 * KRPPCU_H13_WRITE=<file>: write a new h13_golden.h from this run (after a reviewed codegen change).
 * KRPPCU_H13_DUMP=<file>: every image as a text line "<part> <unit> <org> <pc|cpu> <n> <words...>" (diff two runs);
 * KRPPCU_H13_PARTS=<p,...>: only these parts (with the dump: a smaller file). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu_gen.h"
#include "krppc.h"
#include "krppc_kind.h"
#include "memory.h"
#include "krprof.h"
#include "krhot.h"
#include "krledger.h"

#ifdef KRPPC_SIM
#include "h13_golden.h"

extern u32 *krppc_cc_host;

#define FUZZ_N 200
#define DISP_N 500
#define ALT_N 200
#define MEAS_N 200
#define FUZZ_SEED 13001u	/* program seeds: seed * 1000003 + i (disjoint from H4's) */

enum { BR_BRA, BR_BSR, BR_BTS, BR_BFS, BR_JMP, BR_JSR, BR_BRAF, BR_BSRF, BR_RTS, BR_N };
static const char *const br_name[BR_N] = { "bra", "bsr", "bts", "bfs", "jmp", "jsr", "braf", "bsrf", "rts" };
/* d = +2 (the target PC + 8 holds a nop), register R13 */
static const u16 br_word[BR_N] = { 0xA002, 0xB002, 0x8D02, 0x8F02, 0x4D2B, 0x4D0B, 0x0D23, 0x0D03, 0x000B };

static u32 mix(u32 h, u32 v)
{
	h = (h ^ v) * 0x01000193u;
	return h ^ (h >> 15);
}
#define H0 0x811C9DC5u

/* the running part and unit */
static struct part {
	const char *name;
	u32 nunit, images, words, hw, hm;
	u32 *uw, *um;		/* per unit */
} cur;
static u32 unit;
static FILE *dumpf;
static u64 notcompiled;

static void hook(u32 org, const krblk *b, const u32 *w, const u8 *tag, const u16 *kind, const u16 *meta, int n)
{
	u32 hw = cur.uw[unit], hm = cur.um[unit];
	int i;

	hw = mix(hw, (u32)n);
	for (i = 0; i < n; i++) {
		hw = mix(hw, w[i]);
		hm = mix(hm, tag[i] | (u32)meta[i] << 8);
		hm = mix(hm, kind[i]);
	}
	cur.uw[unit] = hw;
	cur.um[unit] = hm;
	cur.images++;
	cur.words += (u32)n;
	if (dumpf) {
		fprintf(dumpf, "%s %u %u %08x %d", cur.name, (unsigned)unit, (unsigned)org,
			b ? (unsigned)((b->pc & ~1u) | b->cpu) : 0u, n);
		for (i = 0; i < n; i++)
			fprintf(dumpf, " %08x", w[i]);
		fputc('\n', dumpf);
	}
}

static int want_part(const char *name)
{
	const char *s = getenv("KRPPCU_H13_PARTS");
	size_t len = strlen(name);
	if (!s || !*s)
		return 1;
	while (*s) {
		const size_t l = strcspn(s, ",");
		if (l == len && !strncmp(s, name, len))
			return 1;
		s += l;
		if (*s == ',')
			s++;
	}
	return 0;
}

/* the results of every part run, for the compare and the writer */
#define MAX_PARTS 8
static struct part done[MAX_PARTS];
static unsigned ndone;

static void begin(const char *name, u32 nunit)
{
	u32 i;
	memset(&cur, 0, sizeof(cur));
	cur.name = name;
	cur.nunit = nunit;
	cur.uw = (u32 *)malloc(nunit * sizeof(u32));
	cur.um = (u32 *)malloc(nunit * sizeof(u32));
	for (i = 0; i < nunit; i++)
		cur.uw[i] = cur.um[i] = H0;
	unit = 0;
}

static void end(void)
{
	u32 i;
	cur.hw = cur.hm = H0;
	for (i = 0; i < cur.nunit; i++) {
		cur.hw = mix(cur.hw, cur.uw[i]);
		cur.hm = mix(cur.hm, cur.um[i]);
	}
	if (ndone < MAX_PARTS)
		done[ndone++] = cur;
}

/* the code window: nops, then the words at KRPPCU_PC */
static void code_window(void)
{
	u32 i;
	for (i = 0; i < KRPPCU_CODE_WIN; i += 2)
		T2WriteWord(HighWram, KRPPCU_CODE_OFF + i, 0x0009);
}

/* one block at KRPPCU_PC from an empty code area */
static void compile_at_pc(const u16 *words, int nput, u16 dslot)
{
	krblk *b;
	krppcu_put_words(KRPPCU_PC, words, nput);
	krppc_reset();
	krppc_sim_fn_truncate((int)krppc_sim_stub_fns);
	b = krppcu_block(KRPPCU_PC, words, 1, dslot);
	if (krppcu_compile(b, NULL) != 1)
		notcompiled++;
	krppcu_progress++;
}

static void part_stubs(void)
{
	begin("stubs", 1);
	hook(0, NULL, krppc_cc_host, krppc_sim_tags, NULL, NULL, 0);	/* the count only */
	{
		u32 i, hw = cur.uw[0], hm = cur.um[0];
		for (i = 0; i < krppc_sim_stub_words; i++) {
			hw = mix(hw, krppc_cc_host[i]);
			hm = mix(hm, krppc_sim_tags[i]);
		}
		cur.uw[0] = hw;
		cur.um[0] = hm;
		cur.words = krppc_sim_stub_words;
	}
	end();
}

static void part_single(const char *name)
{
	u32 w;
	begin(name, KRK_COUNT);
	krppcu_env_reset();
	code_window();
	for (w = 0; w < 0x10000; w++) {
		const u16 words[2] = { (u16)w, 0x0009 };
		unit = krppcu_kind[w];
		compile_at_pc(words, 2, 0x0009);
	}
	end();
}

static void part_slot(void)
{
	u32 w;
	int v;
	begin("slot", BR_N * KRK_COUNT);
	krppcu_env_reset();
	code_window();
	for (v = 0; v < BR_N; v++)
		for (w = 0; w < 0x10000; w++) {
			const u16 words[2] = { br_word[v], (u16)w };
			unit = (u32)v * KRK_COUNT + krppcu_kind[w];
			compile_at_pc(words, 2, (u16)w);
		}
	end();
}

/* H4's program mix (case_fuzz.c make) */
static int make(krg_vec *v, krg_prog *p, u32 ps, int disp)
{
	krg_knobs k;
	krppcu_rng g;

	krg_default(&k);
	krppcu_rng_seed(&g, ps ^ 0x9E3779B9u);
	k.illegal = (krppcu_rnd(&g) & 7) == 0;
	if (krppcu_rnd(&g) % 5 == 0)
		k.max_ops = 40;
	if (krg_generate(p, ps, &k) != 0)
		return -1;
	krg_vec_init(v, p, &g, disp, disp && (krppcu_rnd(&g) & 3) == 0);
	return 0;
}

static krg_prog P;
static krg_vec V;
static krg_snap snaps[KRG_MAX_SLICES];
static u64 genfail;

static void part_fuzz(const char *name, u32 n, u32 seed, int disp)
{
	u32 t;
	begin(name, n);
	for (t = 0; t < n; t++) {
		const u32 ps = seed * 1000003u + t;
		unit = t;
		krppcu_env_reset();
		krppc_sim_fn_truncate((int)krppc_sim_stub_fns);
		memcpy(MSH2, &krppcu_ctx0[0], sizeof(SH2_struct));
		memcpy(SSH2, &krppcu_ctx0[1], sizeof(SH2_struct));
		snprintf(krppcu_where, sizeof(krppcu_where), "case=H13 part=%s prog_seed=%u", name, (unsigned)ps);
		if (make(&V, &P, ps, disp) != 0) {
			genfail++;
			continue;
		}
		krg_run(&V, KRPPCU_JIT, snaps);
	}
	end();
}

/* a unit's name for the report */
static void unit_name(const char *part, u32 u, char *buf, unsigned size)
{
	if (!strcmp(part, "single") || !strcmp(part, "meas_single"))
		snprintf(buf, size, "kind=%s", u < KRK_COUNT ? krppc_kind_name[u] : "?");
	else if (!strcmp(part, "slot"))
		snprintf(buf, size, "branch=%s slot_kind=%s", br_name[u / KRK_COUNT], krppc_kind_name[u % KRK_COUNT]);
	else if (!strcmp(part, "stubs"))
		snprintf(buf, size, "stubs");
	else
		snprintf(buf, size, "prog=%u prog_seed=%u", (unsigned)u,
			 (unsigned)((!strcmp(part, "alt") ? FUZZ_SEED + 2 : !strcmp(part, "meas_fuzz") ? FUZZ_SEED + 3 :
				     !strcmp(part, "fuzz_disp") ? FUZZ_SEED + 1 : FUZZ_SEED) * 1000003u + u));
}

static void write_golden(const char *path)
{
	FILE *f = fopen(path, "w");
	unsigned i, at = 0;
	u32 u;
	if (!f) {
		krppcu_log("h13: cannot write %s", path);
		return;
	}
	fprintf(f, "/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */\n"
		   "/* H13 codegen golden (case_h13.c): written by KRPPCU_H13_WRITE; per part images, words, hashes of the words\n"
		   "   and of the tags / kinds / profile meta, then per unit the two hashes. Regenerate only after a reviewed\n"
		   "   change of the emitted code. */\n"
		   "#define H13_GOLDEN 1\n"
		   "static const struct { const char *name; u32 nunit, images, words, hw, hm, first; } h13_gold[] = {\n");
	for (i = 0; i < ndone; i++) {
		fprintf(f, "\t{ \"%s\", %u, %u, %u, 0x%08x, 0x%08x, %u },\n", done[i].name, (unsigned)done[i].nunit,
			(unsigned)done[i].images, (unsigned)done[i].words, (unsigned)done[i].hw, (unsigned)done[i].hm, at);
		at += done[i].nunit;
	}
	fprintf(f, "};\nstatic const u32 h13_units[][2] = {\n");
	for (i = 0; i < ndone; i++)
		for (u = 0; u < done[i].nunit; u++)
			fprintf(f, "\t{ 0x%08x, 0x%08x },%s\n", (unsigned)done[i].uw[u], (unsigned)done[i].um[u],
				u ? "" : "	/* part start */");
	fprintf(f, "};\n");
	fclose(f);
	krppcu_log("h13: golden written to %s (%u parts, %u units)", path, ndone, at);
}

void krppcu_H13(struct krppcu_res *r, uint32_t seed)
{
	const char *wr = getenv("KRPPCU_H13_WRITE"), *dp = getenv("KRPPCU_H13_DUMP");
	const int mac = krppc_native_mac, bus = krppc_bus_fix, loops = krppc_count_loops, jc = krppc_jump_cache;
	const int f5 = krblk_revive;	/* the golden is the code without F5, word for word: F5 revives (default on) skip builds, so off here */
	unsigned i;

	(void)seed;
	ndone = 0;
	notcompiled = genfail = 0;
	dumpf = dp ? fopen(dp, "w") : NULL;
	krblk_revive = 0;
	{	/* the stubs exist before anything is hashed (the first compile of the process makes them) */
		static const u16 nop2[2] = { 0x0009, 0x0009 };
		krppcu_env_reset();
		krppcu_put_words(KRPPCU_PC, nop2, 2);
		krppcu_compile(krppcu_block(KRPPCU_PC, nop2, 1, 0x0009), NULL);
	}
	krppc_sim_commit_hook = hook;
	if (want_part("stubs"))
		part_stubs();
	if (want_part("single"))
		part_single("single");
	if (want_part("slot"))
		part_slot();
	if (want_part("fuzz_blocks"))
		part_fuzz("fuzz_blocks", FUZZ_N, FUZZ_SEED, 0);
	if (want_part("fuzz_disp"))
		part_fuzz("fuzz_disp", DISP_N, FUZZ_SEED + 1, 1);
	if (want_part("alt")) {
		const int f4l = krppcu_f4l_set(0);	/* F4L (when it exists) off too */
		krppc_native_mac = krppc_bus_fix = krppc_count_loops = krppc_jump_cache = 0;
		part_fuzz("alt", ALT_N, FUZZ_SEED + 2, 1);
		krppcu_f4l_set(f4l);
		krppc_native_mac = mac;
		krppc_bus_fix = bus;
		krppc_count_loops = loops;
		krppc_jump_cache = jc;
	}
#if KR_MEASURE
	if (want_part("meas_single") || want_part("meas_fuzz")) {
		krprof_on = 3;
		krhot_on = 1;
		krl_on = 1;
		if (want_part("meas_single"))
			part_single("meas_single");
		if (want_part("meas_fuzz"))
			part_fuzz("meas_fuzz", MEAS_N, FUZZ_SEED + 3, 1);
		krprof_on = 0;
		krhot_on = 0;
		krl_on = 0;
	}
#endif
	krppc_sim_commit_hook = NULL;
	krppcu_env_reset();
	if (dumpf)
		fclose(dumpf);

	for (i = 0; i < ndone; i++) {
		const struct part *p = &done[i];
		char d[96] = "";
		int ok = -1;	/* -1: no golden for this part */
#ifdef H13_GOLDEN
		unsigned g;
		for (g = 0; g < sizeof(h13_gold) / sizeof(h13_gold[0]); g++)
			if (!strcmp(h13_gold[g].name, p->name)) {
				u32 u;
				ok = h13_gold[g].nunit == p->nunit && h13_gold[g].images == p->images &&
				     h13_gold[g].words == p->words && h13_gold[g].hw == p->hw && h13_gold[g].hm == p->hm;
				for (u = 0; !ok && u < p->nunit && u < h13_gold[g].nunit; u++)
					if (h13_units[h13_gold[g].first + u][0] != p->uw[u] ||
					    h13_units[h13_gold[g].first + u][1] != p->um[u]) {
						unit_name(p->name, u, d, sizeof(d));
						krppcu_fail(r, "part=%s first_unit=%u(%s) %s images=%u:%u words=%u:%u", p->name,
							    (unsigned)u, d, h13_units[h13_gold[g].first + u][0] != p->uw[u] ?
							    "words" : "meta", (unsigned)p->images, (unsigned)h13_gold[g].images,
							    (unsigned)p->words, (unsigned)h13_gold[g].words);
						break;
					}
				if (!ok && !d[0])
					krppcu_fail(r, "part=%s totals images=%u:%u words=%u:%u", p->name, (unsigned)p->images,
						    (unsigned)h13_gold[g].images, (unsigned)p->words, (unsigned)h13_gold[g].words);
			}
#endif
		r->n++;
		krppcu_log("h13 part=%s units=%u images=%u words=%u hw=%08x hm=%08x golden=%s", p->name, (unsigned)p->nunit,
			   (unsigned)p->images, (unsigned)p->words, (unsigned)p->hw, (unsigned)p->hm,
			   ok < 0 ? "none" : ok ? "same" : "DIFF");
		if (ok < 0 && !wr)
			krppcu_fail(r, "part=%s no_golden", p->name);
	}
	krblk_revive = f5;
	krppcu_note(r, "parts=%u not_compiled=%llu genfail=%llu%s%s", ndone, (unsigned long long)notcompiled,
		    (unsigned long long)genfail, wr ? " golden_written" : "", f5 ? " f5_off_here" : "");
	if (wr)
		write_golden(wr);
	for (i = 0; i < ndone; i++) {
		free(done[i].uw);
		free(done[i].um);
	}
}

#else

void krppcu_H13(struct krppcu_res *r, uint32_t seed)
{
	(void)seed;
	r->skip = "x86_only_(simulator_addresses)";
}

#endif
