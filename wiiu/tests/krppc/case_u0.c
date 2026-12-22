/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U0: the harness itself.
 *   U0x  krppcu_exec_blocks (the "run N blocks from a state on a core" entry of a fuzzer / lockstep compare): a dt / bf
 *        count loop (krppc collapses it), a call and return, a store, then bra . (SH2InfiniteLoop), run on the JIT
 *        and on the interpreter from the same state with budgets of 1..200 cycles; contexts and memory must agree */
#include <string.h>
#include "krppcu.h"
#include "memory.h"

void krppcu_U0x(struct krppcu_res *r, uint32_t seed)
{
	static SH2_struct a, b;
	static krppcu_mem pre, ma, mb;
	/* 06004000: mov #n,R0; dt R0; bf -3 (dt); bsr +3 (sub); nop; mov.l R0,@R4; bra . ; nop; [sub:] add #1,R1; rts; nop */
	static const u16 prog[] = { 0xE000, 0x4010, 0x8BFD, 0xB003, 0x0009, 0x2402, 0xAFFE, 0x0009, 0x7101, 0x000B, 0x0009 };
	u16 p[sizeof(prog) / sizeof(prog[0])];
	krppcu_rng g;
	unsigned t;
	u64 blocks = 0;
	char d[120];

	krppcu_rng_seed(&g, seed);
	memcpy(p, prog, sizeof(p));
	for (t = 0; t < 400 * krppcu_scale; t++) {
		int na, nb;
		p[0] = (u16)(0xE000 | (krppcu_rnd(&g) % 40));   /* the loop count (0: 256 rounds of dt) */
		krppcu_put_words(KRPPCU_PC, p, (int)(sizeof(p) / sizeof(p[0])));
		memcpy(&a, MSH2, sizeof(a));
		krppcu_state(&a, &g, 0x2402, -1, krppcu_rnd(&g) & 1);   /* R4: an address for the store */
		a.target_cycles = a.cycles + 1 + krppcu_rnd(&g) % 200;
		a.regs.PR = 0;
		memcpy(&b, &a, sizeof(b));
		krppcu_mem_save(&pre);
		na = krppcu_exec_blocks(KRPPCU_JIT, &a, 64);
		krppcu_mem_save(&ma);
		krppcu_mem_load(&pre);
		nb = krppcu_exec_blocks(KRPPCU_INTERP, &b, 64);
		krppcu_mem_save(&mb);
		krppcu_mem_load(&pre);
		r->n++;
		blocks += na > 0 ? (u64)na : 0;
		if (na < 0 || nb < 0)
			krppcu_fail(r, "trial=%u exec_blocks_failed=%d:%d", t, na, nb);
		else if (krppcu_ctx_cmp(&a, &b, d, sizeof(d)) || krppcu_mem_cmp(&ma, &mb, d, sizeof(d)))
			krppcu_fail(r, "trial=%u n=%u blocks=%d:%d jit:interp %s", t, (unsigned)(p[0] & 0xFF), na, nb, d);
	}
	krppcu_note(r, "blocks_run=%llu", (unsigned long long)blocks);
}
