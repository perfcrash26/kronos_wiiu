/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu: the code under test and its surroundings (krppcu.h). A thin bus: the two SH-2 contexts on core 12, BIOS ROM
 * and both Work RAMs, the memory map of memory.c, no cartridge, VDP, SCU, sound or CD (tests keep their addresses in
 * Work RAM and BIOS ROM). Test blocks, runs of generated code (krppc_run: the simulator on x86, the code itself on the
 * Wii U) and of the interpreter's handlers, context and memory compares, random numbers. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu.h"
#include "krppc.h"
#include "krppc_kind.h"
#include "memory.h"
#include "cs0.h"
#include "yabause.h"
#include "krblk.h"
#include "krsched.h"
#include "sh2int_kronos.h"

#define BUP_HOOK (0x7D600u >> 1)	/* the one entry of the BIOS tables Init leaves hooked */

//////////////////////////////////////////////////////////////////////////////
// random numbers

void krppcu_rng_seed(krppcu_rng *g, uint32_t seed)
{
	g->s = seed * 2654435761u + 0x2545F491u;
	if (!g->s)
		g->s = 1;
}

uint32_t krppcu_rnd(krppcu_rng *g)
{
	g->s ^= g->s << 13;
	g->s ^= g->s >> 17;
	g->s ^= g->s << 5;
	return g->s;
}

uint32_t krppcu_edge(krppcu_rng *g)
{
	static const u32 e[16] = { 0, 1, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0x00008000u, 0xFFFF8000u, 0x00007FFFu,
				   0x0000FFFFu, 0x00010000u, 0x7FFF0000u, 0x80000001u, 0x0000007Fu, 0x00000080u,
				   0xFFFFFF80u, 0x000000FFu };
	return e[krppcu_rnd(g) & 15];
}

//////////////////////////////////////////////////////////////////////////////
// the bus: contexts, memory, the block pool

static int env_state;   /* 0 not tried, 1 ready, -1 failed */
SH2_struct krppcu_ctx0[2];

int krppcu_env_init(void)
{
	static const u16 nops[2] = { 0x0009, 0x0009 };

	if (env_state)
		return env_state == 1 ? 0 : -1;
	env_state = -1;
	memset(&yabsys, 0, sizeof(yabsys));   /* no cache emulation (krppc compiles nothing with it) */
	if (SH2Init(SH2CORE_KRONOS_PPC) != 0 || SH2Core->id != SH2CORE_KRONOS_PPC)
		return -1;
	if (!(BiosRom = T2MemoryInit(0x80000)) || !(HighWram = T2MemoryInit(0x100000)) ||
	    !(LowWram = T2MemoryInit(0x100000)))
		return -1;
	if (CartInit(NULL, CART_NONE) != 0)
		return -1;
	MappedMemoryInit();
	lastHWRamBankCol = lastLWRamBankCol = 0;
	krppc_kinds_init(krppcu_kind);
	/* the block pool is made by the first lookup of the block core: one slice of two nops */
	krppcu_put_words(KRPPCU_PC, nops, 2);
	MSH2->regs.PC = KRPPCU_PC;
	MSH2->cycles = 0;
	SH2Core->Exec(MSH2, 1);
	if (!krblk_pool_base(NULL) || !krppc_active)
		return -1;
	memcpy(&krppcu_ctx0[0], MSH2, sizeof(SH2_struct));
	memcpy(&krppcu_ctx0[1], SSH2, sizeof(SH2_struct));
	env_state = 1;
	return 0;
}

/* the core's messages (libretro.c YuiMsg needs the frontend's log callback; SH2undecoded's report goes there): the
   test link wraps it (-Wl,--wrap=YuiMsg) and counts them */
unsigned krppcu_core_msgs;
void __wrap_YuiMsg(const char *fmt, ...)
{
	(void)fmt;
	krppcu_core_msgs++;
}

int krppcu_fast_init;
static int full_done;	/* a whole Init() of a core without the stop path ran: the quick one can follow */
static opcode_func hook_bup;

#ifndef __wut__
/* x86: the quick Init left what the whole one leaves: every entry of every table, the handler table, the tags */
static void init_check(int blk)
{
	static opcode_func want[0x10000];
	static int have;
	int c, id;
	u32 i, bad = 0;
	if (!have)
		memcpy(want, opcodeTable, sizeof(want));
	have = 1;
	for (c = 0; c < 2; c++)
		for (id = 0; id < 8; id++)
			for (i = 0; i <= (u32)krblk_interp.mask[id]; i++)
				bad += krblk_interp.code[c][id][i] !=
				       (id == 0 && i == BUP_HOOK ? hook_bup : krblk_interp.decode);
	for (i = 0; blk && i < sizeof(krblk_codepg); i++)
		bad += ((const u8 *)krblk_codepg)[i] != 0;
	if (!bad && !memcmp(want, opcodeTable, sizeof(want)))
		return;
	krppcu_log("quick Init differs from the whole one: entries=%u at=%s", (unsigned)bad, krppcu_where);
	abort();
}
#endif

void krppcu_core_init(void)
{
	static const int id[2] = { 1, 6 };	/* krblk_codepg[0] Low, [1] High Work RAM */
	const int blk = SH2Core->id != SH2CORE_KRONOS_INTERPRETER;
	const int plain = !blk || SH2Core->id == SH2CORE_KRONOS_BLOCK || SH2Core->id == SH2CORE_KRONOS_PPC;
	int c, a;
	u32 p, i;

	if (!krppcu_fast_init || !full_done || !plain) {
		SH2Core->Init();
		hook_bup = krblk_interp.code[0][0][BUP_HOOK];
		full_done = plain;
		return;
	}
	for (c = 0; c < 2; c++) {
		opcode_func *t;
		for (a = 0; a < 2; a++)		/* Work RAM: the pages whose tag says an entry was written */
			for (p = 0; p < 0x1000; p++)
				if (krblk_codepg[a][p] & (KRBLK_PG_CODE_M << c)) {
					t = krblk_interp.code[c][id[a]] + (p << KRBLK_PAGE_SHIFT);
					for (i = 0; i < 1u << KRBLK_PAGE_SHIFT; i++)
						t[i] = krblk_interp.decode;
				}
		t = krblk_interp.code[c][0];	/* the BIOS has no tags */
		for (i = 0; i <= (u32)krblk_interp.mask[0]; i++)
			t[i] = krblk_interp.decode;
		t[BUP_HOOK] = hook_bup;
	}
	MSH2->isDelayed = SSH2->isDelayed = 0;
	if (blk) {	/* krblk_init after the tables */
		memset(krblk_codepg, 0, sizeof(krblk_codepg));
		krsched_reset();
		krblk_flush_all();
		krppc_init();
		memset(krblk_stats, 0, sizeof(krblk_stats));
	}
#ifndef __wut__
	init_check(blk);
#endif
}

void krppcu_env_reset(void)
{
	if (env_state != 1)
		return;
	krppcu_core_init();   /* the interpreter's tables back to decode, page tags clear, pool and code area flushed */
	memset(HighWram, 0, 0x100000);
	memset(LowWram, 0, 0x100000);
	lastHWRamBankCol = lastLWRamBankCol = 0;
	memset(krppc_stats, 0, sizeof(krppc_stats));
}

void krppcu_put_words(u32 pc, const u16 *w, int n)
{
	int i;
	for (i = 0; i < n; i++)
		T2WriteWord(HighWram, (pc + 2 * i) & 0xFFFFF, w[i]);
}

//////////////////////////////////////////////////////////////////////////////
// test memory

void krppcu_mem_save(krppcu_mem *m)
{
	memcpy(m->hw, HighWram + KRPPCU_DATA_OFF, KRPPCU_WIN);
	memcpy(m->lw, LowWram + KRPPCU_DATA_OFF, KRPPCU_WIN);
	m->row_hw = lastHWRamBankCol;
	m->row_lw = lastLWRamBankCol;
}

void krppcu_mem_load(const krppcu_mem *m)
{
	memcpy(HighWram + KRPPCU_DATA_OFF, m->hw, KRPPCU_WIN);
	memcpy(LowWram + KRPPCU_DATA_OFF, m->lw, KRPPCU_WIN);
	lastHWRamBankCol = m->row_hw;
	lastLWRamBankCol = m->row_lw;
}

int krppcu_mem_cmp(const krppcu_mem *a, const krppcu_mem *b, char *buf, unsigned size)
{
	unsigned i;
	if (a->row_hw != b->row_hw || a->row_lw != b->row_lw) {
		snprintf(buf, size, "rows=%x/%x:%x/%x", (unsigned)a->row_hw, (unsigned)a->row_lw, (unsigned)b->row_hw,
			 (unsigned)b->row_lw);
		return 1;
	}
	if (memcmp(a->hw, b->hw, KRPPCU_WIN)) {
		for (i = 0; a->hw[i] == b->hw[i]; i++)
			;
		/* the window keeps T2 (host) byte order: name the Saturn address of the word */
		snprintf(buf, size, "mem=0x060%05x:%04x:%04x", (unsigned)((KRPPCU_DATA_OFF + i) & ~1u),
			 T2ReadWord((u8 *)a->hw, i & ~1u), T2ReadWord((u8 *)b->hw, i & ~1u));
		return 1;
	}
	if (memcmp(a->lw, b->lw, KRPPCU_WIN)) {
		for (i = 0; a->lw[i] == b->lw[i]; i++)
			;
		snprintf(buf, size, "mem=0x002%05x:%04x:%04x", (unsigned)((KRPPCU_DATA_OFF + i) & ~1u),
			 T2ReadWord((u8 *)a->lw, i & ~1u), T2ReadWord((u8 *)b->lw, i & ~1u));
		return 1;
	}
	return 0;
}

void krppcu_mem_fill(krppcu_rng *g)
{
	u32 i;
	for (i = 0; i < KRPPCU_WIN; i += 4) {
		T2WriteLong(HighWram, KRPPCU_DATA_OFF + i, krppcu_rnd(g));
		T2WriteLong(LowWram, KRPPCU_DATA_OFF + i, krppcu_rnd(g));
	}
}

static uint32_t fnv(uint32_t h, const u8 *p, size_t n)
{
	while (n--)
		h = (h ^ *p++) * 16777619u;
	return h;
}

uint32_t krppcu_mem_guard(void)
{
	uint32_t h = 2166136261u;
	h = fnv(h, HighWram, KRPPCU_CODE_OFF);   /* all of both RAMs but the code window */
	h = fnv(h, HighWram + KRPPCU_CODE_OFF + KRPPCU_CODE_WIN, 0x100000 - KRPPCU_CODE_OFF - KRPPCU_CODE_WIN);
	return fnv(h, LowWram, 0x100000);
}

//////////////////////////////////////////////////////////////////////////////
// test blocks and runs

krblk *krppcu_block(u32 pc, const u16 *words, int n, u16 dslot)
{
	u32 bytes;
	krblk *b = krblk_pool_base(&bytes) + bytes / sizeof(krblk) - 1;
	int i;

	memset(b, 0, sizeof(*b));
	b->pc = pc;
	b->idx = (pc >> 1) & 0x7FFFF;
	b->n = (u16)n;
	b->end = b->idx + n;
	b->cpu = 0;
	b->area = KRBLK_AREA_HWRAM;
	for (i = 0; i < n; i++) {
		b->insn[i] = words[i];
		b->fn[i] = opcodeTable[words[i]];
	}
	if (krppcu_has_delay(words[n - 1])) {
		b->dslot = dslot;
		b->end++;
	}
	return b;
}

int krppcu_compile(krblk *b, int *native)
{
	const u64 nat0 = krppc_stats[KRPPC_ST_NATIVE];
	int c;

	b->code = NULL;
	c = krppc_compile(MSH2, b);
	if (c == 0) {	/* the code area is full: empty it (nothing is linked: no block of the pool runs) */
		krppc_reset();
		c = krppc_compile(MSH2, b);
	}
	if (native)
		*native = (int)(krppc_stats[KRPPC_ST_NATIVE] - nat0);
	return c == 1 ? 1 : -1;
}

void krppcu_run_jit(SH2_struct *ctx, krblk *b)
{
	ctx->doNotInterrupt = 0;
	krppcu_progress++;
	krppc_run(ctx, b);
}

void krppcu_run_interp(SH2_struct *ctx, const krblk *b)
{
	u32 pc = b->pc;
	int i;

	ctx->doNotInterrupt = 0;
	krppcu_progress++;
	for (i = 0; i < b->n; i++) {
		b->fn[i](ctx);
		pc += 2;
		if (ctx->regs.PC != pc || i == b->n - 1)
			break;
		if (!(ctx->cycles < ctx->target_cycles || ctx->doNotInterrupt))
			break;
		ctx->doNotInterrupt = 0;
	}
}

/* the block at ctx's PC as the block core builds it (Work RAM or BIOS: words up to the first block end or
   KRBLK_MAX_INSNS), without the interpreter's tables: every word is its handler */
static krblk *block_at(SH2_struct *ctx)
{
	static u16 w[KRBLK_MAX_INSNS];
	const u32 pc = ctx->regs.PC;
	u8 *mem;
	u32 mask;
	int n = 0, area;

	switch ((pc >> 20) & 0x1FF) {
	case 0x000: mem = BiosRom; mask = 0x7FFFF; area = KRBLK_AREA_BIOS; break;
	case 0x002: mem = LowWram; mask = 0xFFFFF; area = KRBLK_AREA_LWRAM; break;
	default:
		if (((pc >> 20) & 0x1F0) != 0x060)
			return NULL;
		mem = HighWram; mask = 0xFFFFF; area = KRBLK_AREA_HWRAM;
	}
	while (n < KRBLK_MAX_INSNS) {
		w[n] = T2ReadWord(mem, (pc + 2 * n) & mask);
		if (krppcu_block_end(w[n++]))
			break;
	}
	{
		krblk *b = krppcu_block(pc, w, n, T2ReadWord(mem, (pc + 2 * n) & mask));
		b->area = (u8)area;
		b->idx = (pc >> 1) & (mask >> 1);
		b->end = b->idx + n + (krppcu_has_delay(w[n - 1]) ? 1 : 0);
		b->cpu = (u8)ctx->isslave;
		return b;
	}
}

/* The jump cache empty, if the dispatcher filled it since the last call: these blocks are not the block core's, and the
   programs are written to memory without a word to it, so the entries of an earlier dispatcher run may lead to its code. */
static void jc_empty(void)
{
	static u64 fills;
	u32 c, i;
	if (krppc_stats[KRPPC_ST_JC_FILLS] == fills)
		return;
	fills = krppc_stats[KRPPC_ST_JC_FILLS];
	for (c = 0; c < 2; c++)
		for (i = 0; i < KRPPC_JC_N; i++)
			krppc_jc[c][i].pc = (i ^ 1) << 1;	/* a PC of the slot beside it */
}

int krppcu_exec_blocks(int core, SH2_struct *ctx, int nblocks)
{
	int i;
	if (core == KRPPCU_JIT)
		jc_empty();
	for (i = 0; i < nblocks; i++) {
		krblk *b;
		if (!(ctx->cycles < ctx->target_cycles || ctx->doNotInterrupt))
			break;
		if (!(b = block_at(ctx)))
			return -1;
		if (core == KRPPCU_JIT) {
			if (krppcu_compile(b, NULL) != 1)
				return -1;
			krppcu_run_jit(ctx, b);
		} else
			krppcu_run_interp(ctx, b);
	}
	return i;
}

//////////////////////////////////////////////////////////////////////////////
// context compare

#define F(name, field) { offsetof(SH2_struct, field), sizeof(((SH2_struct *)0)->field), name }
static const struct { size_t off, size; const char *name; } fields[] = {
	F("R0", regs.R[0]), F("R1", regs.R[1]), F("R2", regs.R[2]), F("R3", regs.R[3]), F("R4", regs.R[4]),
	F("R5", regs.R[5]), F("R6", regs.R[6]), F("R7", regs.R[7]), F("R8", regs.R[8]), F("R9", regs.R[9]),
	F("R10", regs.R[10]), F("R11", regs.R[11]), F("R12", regs.R[12]), F("R13", regs.R[13]), F("R14", regs.R[14]),
	F("R15", regs.R[15]), F("SR", regs.SR.all), F("GBR", regs.GBR), F("VBR", regs.VBR), F("MACH", regs.MACH),
	F("MACL", regs.MACL), F("PR", regs.PR), F("PC", regs.PC), F("cycles", cycles), F("target", target_cycles),
	F("dni", doNotInterrupt), F("abus", isAccessingCPUBUS), F("blocked", isBlocked), F("depth", branchDepth),
	F("ira", interruptReturnAddress), F("delayed", isDelayed), F("sleeping", isSleeping),
	F("intPriority", intPriority), F("intVector", intVector),
};
#undef F

const char *krppcu_ctx_field(size_t off)
{
	static char buf[32];
	unsigned i;
	for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++)
		if (off >= fields[i].off && off < fields[i].off + fields[i].size)
			return fields[i].name;
	snprintf(buf, sizeof(buf), "byte%u", (unsigned)off);
	return buf;
}

static u32 field_val(const SH2_struct *c, size_t off)
{
	unsigned i;
	for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++)
		if (off >= fields[i].off && off < fields[i].off + fields[i].size) {
			const u8 *p = (const u8 *)c + fields[i].off;
			return fields[i].size == 4 ? *(const u32 *)p : fields[i].size == 2 ? *(const u16 *)p : *p;
		}
	return ((const u8 *)c)[off];
}

int krppcu_ctx_cmp(const SH2_struct *a, const SH2_struct *b, char *buf, unsigned size)
{
	const size_t io = offsetof(SH2_struct, instruction), ie = io + sizeof(a->instruction);
	const u8 *p = (const u8 *)a, *q = (const u8 *)b;
	size_t i;

	if (!memcmp(p, q, io) && !memcmp(p + ie, q + ie, sizeof(SH2_struct) - ie))
		return 0;
	for (i = 0; i < sizeof(SH2_struct); i++)
		if ((i < io || i >= ie) && p[i] != q[i])
			break;
	snprintf(buf, size, "%s=%x:%x", krppcu_ctx_field(i), (unsigned)field_val(a, i), (unsigned)field_val(b, i));
	return 1;
}
