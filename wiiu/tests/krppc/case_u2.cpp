/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U2: the upstream per-opcode SH-2 tests (yabause/src/port/linux/test/*_test.cpp, googletest) built unchanged against
 * gtest_shim/ (no googletest in the image) and run twice from the same start:
 *   U2i  on Kronos's interpreter: SH2TestExec / Exec run one table entry (SH2KronosInterpreterTestExec)
 *   U2j  on krppc: the same entry as a one-instruction block, compiled and run as generated code (the simulator on
 *        x86); a decode entry first fetches the word as decode() does (same bus flag, row cycles), other hooks run
 *        through the interpreter (counted in the note)
 * U2i fails = upstream expectations the interpreter does not meet; U2j fails = tests whose outcome (pass/fail, or the
 * registers and cycles after the test) differs from U2i. */
#include <stdio.h>
#include <string.h>
#include <vector>
#include "gtest/gtest.h"
extern "C" {
#include "krppcu.h"
#include "krppc.h"
#include "memory.h"
}

namespace {
struct test_entry {
	const char *fixture, *name;
	krppcu_gtest_make make;
};
std::vector<test_entry> &registry()
{
	static std::vector<test_entry> r;
	return r;
}
char cur_fail[200];
int cur_failed;
int jit_mode;
unsigned via_table, via_jit;
}

krppcu_gtest_reg::krppcu_gtest_reg(const char *fixture, const char *name, krppcu_gtest_make make)
{
	registry().push_back(test_entry{ fixture, name, make });
}

void krppcu_gtest_failed(const char *file, int line, const char *expr, unsigned long long want, unsigned long long got)
{
	if (!cur_failed++) {
		const char *f = strrchr(file, '/');
		snprintf(cur_fail, sizeof(cur_fail), "%s:%d:%s:want=%llx:got=%llx", f ? f + 1 : file, line, expr, want, got);
	}
}

/* the upstream fixtures call initEmulation(): the runner's bus is up already */
extern "C" void initEmulation(void)
{
	krppcu_env_init();
}

/* one table entry of ctx's CPU at PC, as SH2KronosInterpreterTestExec runs it, through krppc */
static void FASTCALL jit_exec(SH2_struct *ctx, u32 cycles)
{
	const u32 pc = ctx->regs.PC;
	const u32 id = krblk_interp.id[(pc >> 20) & 0xFFF];
	opcode_func *e = &krblk_interp.code[ctx->isslave][id][(pc >> 1) & krblk_interp.mask[id]];
	u16 w;
	krblk *b;

	if (!jit_mode || ((pc >> 20) & 0x1F0) != 0x060) {
		via_table += jit_mode;
		SH2KronosInterpreterTestExec(ctx, cycles);
		return;
	}
	if (*e == krblk_interp.decode) {   /* decode(): the fetch through memory, then the handler goes in the table */
		w = krfetchlist[(pc >> 20) & 0xFFF](ctx, pc);
		*e = opcodeTable[w];
		krblk_decoded(ctx->isslave, (int)id, (pc >> 1) & krblk_interp.mask[id]);
	} else
		w = T2ReadWord(HighWram, pc & 0xFFFFF);
	if (*e != opcodeTable[w]) {   /* another hook */
		via_table++;
		SH2KronosInterpreterTestExec(ctx, cycles);
		return;
	}
	b = krppcu_block(pc, &w, 1, T2ReadWord(HighWram, (pc + 2) & 0xFFFFF));
	if (krppcu_compile(b, NULL) != 1) {
		via_table++;
		SH2KronosInterpreterTestExec(ctx, cycles);
		return;
	}
	via_jit++;
	ctx->target_cycles = ctx->cycles + cycles;
	krppc_run(ctx, b);
	ctx->target_cycles = 0;
}

struct outcome {
	int failed;
	u32 hash;
	char fail[200];
};

static u32 regs_hash(u32 c0)
{
	u32 h = 2166136261u;
	const u8 *p = (const u8 *)&MSH2->regs;
	for (size_t i = 0; i < sizeof(MSH2->regs); i++)
		h = (h ^ p[i]) * 16777619u;
	return (h ^ (MSH2->cycles - c0)) * 16777619u;   /* the test's own cycles (they add up across tests) */
}

static void run_all(std::vector<outcome> &out, int mode)
{
	SH2Interface_struct shim = *SH2Core, *const real = SH2Core;
	shim.Exec = jit_exec;
	shim.TestExec = jit_exec;
	SH2Core = &shim;
	jit_mode = mode;
	out.clear();
	for (const test_entry &t : registry()) {
		outcome o;
		::testing::Test *x;
		const u32 c0 = MSH2->cycles;
		cur_failed = 0;
		cur_fail[0] = 0;
		x = t.make();
		x->SetUp();
		x->TestBody();
		x->TearDown();
		delete x;
		o.failed = cur_failed;
		o.hash = regs_hash(c0);
		snprintf(o.fail, sizeof(o.fail), "%s.%s:%s", t.fixture, t.name, cur_fail);
		out.push_back(o);
	}
	SH2Core = real;
}

/* Upstream expectations Kronos's interpreter does not meet, and why (checked 12-15 on s12): the tests write and read
   longs at addresses that are 2 mod 4 (an address error on the SH-2; Kronos's Work RAM accessors read the aligned
   long), and expect PC-relative bases of (PC & ~3) where the SH-2 and Kronos use (PC + 4) & ~3. A known test that
   starts to pass, or any other failure, fails U2i. */
static const struct { const char *test, *why; } known[] = {
	{ "MovaTest.mova", "pc_relative_base" }, { "MovaTest.movli", "unaligned_long_and_pc_base" },
	{ "MovaTest.movbs", "pc_relative_base" }, { "MovaTest.movll4", "unaligned_long" },
	{ "MovaTest.movls4", "unaligned_long" }, { "MovaTest.movll0", "unaligned_long" },
	{ "MovaTest.movbs0", "unaligned_long" }, { "MovaTest.movws0", "unaligned_long" },
	{ "MovaTest.movls0", "unaligned_long" }, { "MovaTest.movllg", "unaligned_long" },
	{ "MovaTest.movbsg", "unaligned_long" }, { "MovaTest.movwsg", "unaligned_long" },
	{ "MovaTest.movlsg", "unaligned_long" },
};

static const char *known_why(const char *fail)
{
	for (const auto &k : known) {
		const size_t n = strlen(k.test);
		if (!strncmp(fail, k.test, n) && fail[n] == ':')
			return k.why;
	}
	return NULL;
}

static std::vector<outcome> interp_out;
static SH2_struct start_ctx;

extern "C" void krppcu_U2i(struct krppcu_res *r, uint32_t seed)
{
	unsigned i, nknown = 0, i_known;
	(void)seed;
	memcpy(&start_ctx, MSH2, sizeof(start_ctx));
	run_all(interp_out, 0);
	for (i = 0; i < interp_out.size(); i++) {
		const char *why = known_why(interp_out[i].fail);
		r->n++;
		if (interp_out[i].failed && why) {
			nknown++;
			krppcu_log("U2i known upstream deviation (%s): %s", why, interp_out[i].fail);
		} else if (interp_out[i].failed)
			krppcu_fail(r, "%s", interp_out[i].fail);
		else if (why)
			krppcu_fail(r, "%s:known_failure_now_passes", interp_out[i].fail);
	}
	i_known = sizeof(known) / sizeof(known[0]);
	if (nknown != i_known)
		krppcu_note(r, "known_listed=%u", i_known);
	krppcu_note(r, "tests=%u known_upstream_deviations=%u", (unsigned)registry().size(), nknown);
}

extern "C" void krppcu_U2j(struct krppcu_res *r, uint32_t seed)
{
	std::vector<outcome> jit_out;
	unsigned i, both = 0;
	(void)seed;
	if (interp_out.size() != registry().size()) {
		r->skip = "needs_U2i_first";
		return;
	}
	memcpy(MSH2, &start_ctx, sizeof(start_ctx));
	via_table = via_jit = 0;
	run_all(jit_out, 1);
	for (i = 0; i < jit_out.size(); i++) {
		r->n++;
		both += jit_out[i].failed && interp_out[i].failed;
		if (!!jit_out[i].failed != !!interp_out[i].failed || jit_out[i].hash != interp_out[i].hash) {
			krppcu_fail(r, "%s:interp_failed=%d:regs_differ=%d", jit_out[i].fail, interp_out[i].failed,
				    jit_out[i].hash != interp_out[i].hash);
			krppcu_log("U2j differs from the interpreter: %s (interpreter failed %d, regs differ %d)", jit_out[i].fail,
				   interp_out[i].failed, jit_out[i].hash != interp_out[i].hash);
		}
	}
	krppcu_note(r, "tests=%u entries_jit=%u entries_table=%u failing_on_both=%u", (unsigned)registry().size(),
		    via_jit, via_table, both);
}
