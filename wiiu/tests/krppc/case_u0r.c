/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U0r: the scratch-register checker itself (krppc_reg.h, krppc_regcheck.c; built in with KRPPC_REGCHECK=1, x86). Every
 * violation it exists for is reported, correct use is not, and for each instruction form krppc emits it demands
 * exactly the scratch registers the instruction names. (The runner fails any case in which it reports one.) */
#include <string.h>
#include "krppcu.h"
#include "krppc_reg.h"

#ifdef KRPPC_REGCHECK

static u32 d_form(u32 op, u32 d, u32 a) { return op << 26 | d << 21 | a << 16 | 8; }
static u32 x_form(u32 d, u32 a, u32 b, u32 xo) { return 31u << 26 | d << 21 | a << 16 | b << 11 | xo << 1; }

/* the number of violations the calls since the last one made */
static u32 news(void)
{
	static u32 last;
	const u32 n = krppc_rc_errors - last;
	last = krppc_rc_errors;
	return n;
}

static void want(struct krppcu_res *r, const char *what, u32 n)
{
	const u32 got = news();
	r->n++;
	if (got != n)
		krppcu_fail(r, "%s violations=%u:%u", what, (unsigned)got, (unsigned)n);
}

void krppcu_U0r(struct krppcu_res *r, uint32_t seed)
{
	static const int regs[] = { 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
	/* r4 = field 21, r5 = field 16, r6 = field 11 */
	const struct { const char *what; u32 insn, named; } forms[] = {
		{ "addi", d_form(14, 4, 5), XBIT(4) | XBIT(5) },
		{ "li", d_form(14, 4, 0), XBIT(4) },
		{ "lis", d_form(15, 4, 0), XBIT(4) },
		{ "lwz", d_form(32, 4, 5), XBIT(4) | XBIT(5) },
		{ "lwz_ctx", d_form(32, 4, 31), XBIT(4) },
		{ "stb", d_form(38, 4, 5), XBIT(4) | XBIT(5) },
		{ "sth_r0", d_form(44, 0, 31), XBIT(0) },
		{ "cmpwi", d_form(11, 4, 5), XBIT(5) },
		{ "cmplwi", d_form(10, 4, 5), XBIT(5) },
		{ "rlwinm", d_form(21, 4, 5), XBIT(4) | XBIT(5) },
		{ "rlwimi", d_form(20, 4, 5), XBIT(4) | XBIT(5) },
		{ "andi.", d_form(28, 4, 5), XBIT(4) | XBIT(5) },
		{ "xoris", d_form(27, 4, 5), XBIT(4) | XBIT(5) },
		{ "b", 18u << 26 | 4u << 21, 0 },
		{ "bc", d_form(16, 4, 5), 0 },
		{ "add", x_form(4, 5, 6, 266), XBIT(4) | XBIT(5) | XBIT(6) },
		{ "and", x_form(4, 5, 6, 28), XBIT(4) | XBIT(5) | XBIT(6) },
		{ "mullw", x_form(4, 5, 6, 235), XBIT(4) | XBIT(5) | XBIT(6) },
		{ "divwu", x_form(4, 5, 6, 459), XBIT(4) | XBIT(5) | XBIT(6) },
		{ "neg", x_form(4, 5, 0, 104), XBIT(4) | XBIT(5) },
		{ "cntlzw", x_form(4, 5, 0, 26), XBIT(4) | XBIT(5) },
		{ "extsb", x_form(4, 5, 0, 954), XBIT(4) | XBIT(5) },
		{ "extsh", x_form(4, 5, 0, 922), XBIT(4) | XBIT(5) },
		{ "srawi", x_form(4, 5, 6, 824), XBIT(4) | XBIT(5) },
		{ "cmpw", x_form(4, 5, 6, 0), XBIT(5) | XBIT(6) },
		{ "cmplw", x_form(4, 5, 6, 32), XBIT(5) | XBIT(6) },
		{ "mfcr", x_form(4, 5, 6, 19), XBIT(4) },
		{ "mtspr", x_form(4, 5, 6, 467), XBIT(4) },
		{ "lbzx", x_form(4, 5, 6, 87), XBIT(4) | XBIT(5) | XBIT(6) },
		{ "lhax", x_form(4, 28, 6, 343), XBIT(4) | XBIT(6) },
		{ "stwx", x_form(4, 28, 6, 151), XBIT(4) | XBIT(6) },
	};
	const u32 e0 = krppc_rc_errors;
	char first[sizeof(krppc_rc_first)];
	unsigned i, k;

	(void)seed;
	memcpy(first, krppc_rc_first, sizeof(first));
	krppc_rc_quiet = 1;
	krppc_rc_begin();
	news();
	rget(XV); rget(XA);
	krppc_rc_word(x_form(3, 3, 4, 266));
	rput2(XV, XA);
	krppc_rc_insn_end();
	want(r, "correct_use", 0);
	rget(XV); rget(XV);
	want(r, "taken_twice", 1);
	rput(XV);
	krppc_rc_word(d_form(14, 3, 3));
	want(r, "used_after_release", 1);
	rput(XV);
	want(r, "released_twice", 1);
	rget(X8);
	krppc_rc_insn_end();
	want(r, "held_at_the_end", 1);
	rget(XA); rget(XB);
	rcall(XBIT(XA) | XBIT(XB));
	krppc_rc_insn_end();
	want(r, "call_takes_its_arguments", 0);
	rget(XA); rget(X7);
	rcall(XBIT(XA));
	want(r, "held_across_a_call", 1);
	rcall(XBIT(XA));
	want(r, "argument_not_held", 1);
	krppc_rc_insn_end();
	want(r, "nothing_left", 0);
	for (i = 0; i < sizeof(forms) / sizeof(forms[0]); i++)
		for (k = 0; k < sizeof(regs) / sizeof(regs[0]); k++) {	/* every register held but one */
			unsigned j;
			for (j = 0; j < sizeof(regs) / sizeof(regs[0]); j++)
				if (j != k)
					rget(regs[j]);
			krppc_rc_word(forms[i].insn);
			for (j = 0; j < sizeof(regs) / sizeof(regs[0]); j++)
				if (j != k)
					rput(regs[j]);
			want(r, forms[i].what, forms[i].named >> regs[k] & 1);
		}
	krppc_rc_end();
	rput(XV);
	want(r, "off", 0);
	krppc_rc_quiet = 0;
	krppc_rc_errors = e0;
	memcpy(krppc_rc_first, first, sizeof(first));
}

#else

void krppcu_U0r(struct krppcu_res *r, uint32_t seed)
{
	(void)seed;
	r->skip = "built_without_KRPPC_REGCHECK";
}

#endif
