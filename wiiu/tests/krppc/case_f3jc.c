/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* The jump cache (krppc.h krppc_jc; krppc.c emit_jump_stub, jc_fill, krppc_discarded):
 *   F3g  the lookup itself, entry by entry: a block ending with jmp, jsr, braf, bsrf or rts, on either CPU, the slot setting
 *        doNotInterrupt or not, the budget used up, just left or wide, and the target's entry valid, cleared, of another
 *        target of the slot, of the target through another mirror, or valid for the other CPU only. The entry's code is
 *        the exit stub, so a hit returns 0 and leaves regs.PC behind; a miss returns KRPPC_REC_JUMP with regs.PC (and
 *        doNotInterrupt) stored; a used-up budget returns 0 with regs.PC stored. Every cleared entry is of another slot.
 *   F3h  it is used: call and return loops, long slices: entries from the dispatcher with it on and off
 * That every entry leads to the live block of its PC is checked after each slice of every dispatcher-level run
 * (krppcu_loop.c kl_jc_audit). */
#include <stdio.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"

extern u32 krppc_cc_base, krppc_stub_exit;

enum { E_VALID, E_CLEARED, E_OTHER, E_MIRROR, E_OTHER_CPU, E_N };
static const char *const e_name[E_N] = { "valid", "cleared", "other_target", "other_mirror", "other_cpu" };
enum { B_USED, B_LAST, B_WIDE, B_N };
static const char *const b_name[B_N] = { "used_up", "one_left", "wide" };
static const struct { const char *name; u16 w; } jumps[5] = {
	{ "jmp", 0x432B }, { "jsr", 0x430B }, { "braf", 0x0323 }, { "bsrf", 0x0303 }, { "rts", 0x000B } };

/* empties every entry (what krppc_reset does: the words are written by the recompiler only, here by hand) */
static void all_clear(void)
{
	u32 c, i;
	for (c = 0; c < 2; c++)
		for (i = 0; i < KRPPC_JC_N; i++)
			krppc_jc[c][i].pc = (i ^ 1) << 1;
}

void krppcu_F3g(struct krppcu_res *r, uint32_t seed)
{
	static SH2_struct S, A, B;
	static krppcu_mem pre;
	krppcu_rng g;
	unsigned s, t, hits = 0, misses = 0, tests = 0;
	u32 c, i;

	if (!krppc_jump_cache) {
		r->skip = "jump_cache_off";
		return;
	}
	krppc_reset();	/* every entry clear: of another slot, so no target of this one matches */
	for (c = 0; c < 2; c++)
		for (i = 0; i < KRPPC_JC_N; i++) {
			r->n++;
			if (KRPPC_JC_SLOT(krppc_jc[c][i].pc) == i)
				krppcu_fail(r, "cleared_entry_matches cpu=%u slot=%u", (unsigned)c, (unsigned)i);
		}
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		krppcu_mem_fill(&g);
		for (t = 0; t < krppcu_n(8) * 5 * 2 * 2 * E_N * B_N; t++) {
			unsigned x = t;
			const int j = (int)(x % 5), dni = (int)((x /= 5) % 2), cpu = (int)((x /= 2) % 2);
			const int e = (int)((x /= 2) % E_N), b = (int)((x /= E_N) % B_N);
			const u16 w[3] = { 0x7101, jumps[j].w, dni ? 0x0012 : 0x7501 };	/* stc GBR,R0; add #1,R5 */
			const u32 high[4] = { 0, 0x20000000u, 0x01000000u, 0x21F00000u };
			const u32 to = (0x06000000u | (krppcu_rnd(&g) & 0xFFFFEu)) ^ high[krppcu_rnd(&g) & 3];
			const u32 hit_code = krppc_cc_base + krppc_stub_exit * 4;
			krppc_jc_ent *ent = &krppc_jc[cpu][KRPPC_JC_SLOT(to)];
			const int want_hit = e == E_VALID && (b != B_USED || dni);
			const int want_test = b == B_USED && !dni;
			u32 rec, cyc;
			char d[160];
			krblk *k;

			krppcu_put_words(KRPPCU_PC, w, 3);
			k = krppcu_block(KRPPCU_PC, w, 2, w[2]);
			k->cpu = (u8)cpu;
			if (krppcu_compile(k, NULL) != 1) {
				krppcu_fail(r, "%s not_compiled", jumps[j].name);
				continue;
			}
			memcpy(&S, cpu ? SSH2 : MSH2, sizeof(S));
			for (i = 0; i < 16; i++)
				S.regs.R[i] = krppcu_rnd(&g);
			S.regs.R[3] = j == 2 || j == 3 ? to - (KRPPCU_PC + 2 + 4) : to;
			S.regs.PR = to;
			S.regs.SR.all = 0xF0 | (krppcu_rnd(&g) & 1);
			S.regs.PC = KRPPCU_PC;
			S.cycles = 1000 + (krppcu_rnd(&g) & 0xFF);
			S.target_cycles = S.cycles + 100000;
			S.isAccessingCPUBUS = 1;
			S.isDelayed = 0;
			S.interruptReturnAddress = 0;
			S.branchDepth = 0;
			S.doNotInterrupt = 0;
			/* the interpreter: the state and the cycles at the jump */
			memcpy(&B, &S, sizeof(B));
			krppcu_mem_save(&pre);
			krppcu_run_interp(&B, k);
			krppcu_mem_load(&pre);
			cyc = B.cycles;
			S.target_cycles = b == B_USED ? cyc : b == B_LAST ? cyc + 1 : S.target_cycles;
			B.target_cycles = S.target_cycles;
			all_clear();
			switch (e) {
			case E_VALID: ent->pc = to; break;
			case E_OTHER: ent->pc = to ^ (KRPPC_JC_N << 1) << (krppcu_rnd(&g) % 6); break;
			case E_MIRROR: ent->pc = to ^ (krppcu_rnd(&g) & 1 ? 0x20000000u : 0x00100000u); break;
			case E_OTHER_CPU: krppc_jc[!cpu][KRPPC_JC_SLOT(to)] = (krppc_jc_ent){ to, hit_code }; break;
			}
			ent->code = hit_code;
			memcpy(&A, &S, sizeof(A));
			rec = krppc_run(&A, k);
			krppcu_mem_load(&pre);
			r->n++;
			/* what the stub may leave as it is: PC on a hit; doNotInterrupt on a hit with dni */
			if (want_hit) {
				if (A.regs.PC != to - 2 && A.regs.PC != KRPPCU_PC)
					krppcu_fail(r, "%s:%s hit pc_stored=%x", jumps[j].name, e_name[e], (unsigned)A.regs.PC);
				A.regs.PC = B.regs.PC;
				A.doNotInterrupt = B.doNotInterrupt;
			}
			hits += want_hit;
			tests += want_test;
			misses += !want_hit && !want_test;
			if (rec != (want_hit || want_test ? 0 : KRPPC_REC_JUMP))
				krppcu_fail(r, "%s:cpu%d:dni%d:%s:%s rec=%x", jumps[j].name, cpu, dni, e_name[e], b_name[b], (unsigned)rec);
			else if (krppcu_ctx_cmp(&A, &B, d, sizeof(d)))
				krppcu_fail(r, "%s:cpu%d:dni%d:%s:%s jit:interp %s", jumps[j].name, cpu, dni, e_name[e], b_name[b], d);
		}
	}
	krppc_reset();
	if (!hits || !misses || !tests)
		r->bad = 1;
	krppcu_note(r, "hits=%u misses=%u budget_exits=%u", hits, misses, tests);
}

//////////////////////////////////////////////////////////////////////////////
// F3h

void krppcu_F3h(struct krppcu_res *r, uint32_t seed)
{
	const int keep = krppc_jump_cache;
	static kl_run run;
	static kla a;
	krppcu_rng g;
	unsigned long long on = 0, off = 0, jumps_run = 0;
	unsigned s, t;
	int i, way;

	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(12); t++) {
			const int low = (int)(t & 1), n = 1 + (int)(t % 5);
			const u32 rounds = 200;
			char what[64];
			/* n calls by jsr, the last one tail-called by jmp, each back by rts; `rounds` times */
			kla_init(&a, low ? 0x00208000u : 0x06008000u);
			kla_label(&a, 0);
			for (i = 0; i < n; i++) {
				kla_w(&a, SH_JSR(8 + i % 4));
				kla_w(&a, SH_ADDI(1 + i, 1));
			}
			kla_w(&a, SH_DT(14));
			kla_br(&a, SH_BF, 0);
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			for (i = 0; i < 4; i++) {
				kla_label(&a, 1 + i);
				kla_w(&a, SH_ADD(1, 2));
				if (i == 3)
					kla_w(&a, SH_JMP(8));
				else
					kla_w(&a, SH_RTS);
				kla_w(&a, SH_XOR(2, 3 + i));
			}
			if (kla_end(&a)) {
				r->bad = 1;
				return;
			}
			memset(HighWram, 0, 0x100000);
			memset(LowWram, 0, 0x100000);
			kla_put(&a);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, a.base, 0);
			for (i = 0; i < 4; i++)
				run.m.regs.R[8 + i] = kla_at(&a, 1 + i);
			run.m.regs.R[14] = rounds;
			run.slices = 3;
			run.q[0] = run.q[1] = run.q[2] = 100000;
			for (way = 1; way >= 0; way--) {
				krppc_jump_cache = way;
				snprintf(what, sizeof(what), "F3h:jitjc=%d:seed=%u:t=%u", way, seed + s, t);
				kl_diff(r, &run, what);
				if (way)
					on += run.jit[KRPPC_ST_ENTERS];
				else
					off += run.jit[KRPPC_ST_ENTERS];
			}
			jumps_run += 2ull * (unsigned)n * rounds + (n > 3 ? rounds : 0);
		}
	}
	krppc_jump_cache = keep;
	/* off: an entry a jump, but the first visit of an address (its table entry is decode: the interpreter's call, not
	   counted); on: the blocks' first entries and the links' (about 10 a run of 400 to 2200 jumps). Linking off
	   (nolink): nothing is filled */
	if (off * 100 < jumps_run * 99 || (kl_linking() ? on * 50 > jumps_run : on * 100 < jumps_run * 99))
		krppcu_fail(r, "entries on=%llu off=%llu jumps=%llu", on, off, jumps_run);
	krppcu_note(r, "jumps=%llu entries_on=%llu entries_off=%llu linking=%s", jumps_run, on, off, kl_linking() ? "on" : "off");
}
