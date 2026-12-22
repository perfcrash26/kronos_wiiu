/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu_loop: whole-slice differential runs through the dispatcher, the SH-2 assembler, the test device
 * (krppcu_loop.h). */
#ifdef __wut__
#include <coreinit/codegen.h>
#include <coreinit/thread.h>
#else
#include <pthread.h>
#endif
#include <stdio.h>
#include <string.h>
#include "krppcu_loop.h"
#include "krppc.h"
#include "krsched.h"
#include "memory.h"
#include "sh2int_kronos.h"

extern int kr_wn_filter;

//////////////////////////////////////////////////////////////////////////////
// the assembler

void kla_init(kla *a, u32 base)
{
	memset(a, 0, sizeof(*a));
	a->base = base;
	memset(a->lab, 0xFF, sizeof(a->lab));
}

int kla_w(kla *a, u16 w)
{
	if (a->n < KLA_MAX)
		a->w[a->n] = w;
	return a->n++;
}

void kla_org(kla *a, u32 addr)
{
	while (a->base + 2u * (u32)a->n < addr)
		kla_w(a, SH_NOP);
}

void kla_label(kla *a, int id)
{
	a->lab[id] = a->n;
}

void kla_br(kla *a, u16 op, int id)
{
	if (a->nfix < (int)(sizeof(a->fix) / sizeof(a->fix[0]))) {
		a->fix[a->nfix].at = a->n;
		a->fix[a->nfix++].lab = id;
	}
	kla_w(a, op);
}

u32 kla_at(const kla *a, int id)
{
	return a->base + 2u * (u32)a->lab[id];
}

int kla_end(kla *a)
{
	int i;
	if (a->n > KLA_MAX)
		return -1;
	for (i = 0; i < a->nfix; i++) {
		const int at = a->fix[i].at, to = a->lab[a->fix[i].lab];
		const int d = to - at - 2;   /* target = branch + 4 + 2 * d */
		const int wide = (a->w[at] & 0xE000) == 0xA000;   /* bra / bsr */
		if (to < 0 || (wide ? d < -2048 || d > 2047 : d < -128 || d > 127))
			return -1;
		a->w[at] |= (u16)(d & (wide ? 0xFFF : 0xFF));
	}
	return 0;
}

static u8 *mem_of(u32 addr, u32 *mask)
{
	const u32 hi = (addr >> 20) & 0x1FF;
	if ((hi & 0x1F0) == 0x060) {
		*mask = 0xFFFFF;
		return HighWram;
	}
	if (hi == 0x002) {
		*mask = 0xFFFFF;
		return LowWram;
	}
	*mask = 0x7FFFF;
	return BiosRom;
}

void kla_put(const kla *a)
{
	u32 mask;
	u8 *m = mem_of(a->base, &mask);
	int i;
	for (i = 0; i < a->n && i < KLA_MAX; i++)
		T2WriteWord(m, (a->base + 2u * (u32)i) & mask, a->w[i]);
}

//////////////////////////////////////////////////////////////////////////////
// the test device

#define DEV_PAGE 0x100
kl_dev kl_device;
u32 kl_cuts;
kl_logent kl_log[2][KL_LOG];
int kl_log_core;
void SH2IntcSetIrl(SH2_struct *sh, u8 irl, u8 d);
void SH2IntcSetNmi(SH2_struct *sh);
static readbytefunc o_rb, o_crb;
static readwordfunc o_rw, o_crw;
static readlongfunc o_rl, o_crl;
static writebytefunc o_wb, o_cwb;
static writewordfunc o_ww, o_cww;
static writelongfunc o_wl, o_cwl;

static void dev_at(const SH2_struct *c)
{
	if (c) {
		kl_device.at_pc = c->regs.PC;
		kl_device.at_cycles = c->cycles;
	}
}

/* a load: the side effect (KL_DEV_RIRL) and the counter */
static u32 dev_load(SH2_struct *c, u32 a)
{
	const u32 v = kl_device.loads++;
	dev_at(c);
	if (c && (a & 0xC0) == KL_DEV_RIRL && (a & 0x3C))
		SH2IntcSetIrl(c, (u8)((a >> 2) & 15), 0);
	return v;
}

static void dev_log(const SH2_struct *c, u32 v)
{
	if (kl_device.nlog < KL_LOG) {
		kl_logent *e = &kl_log[kl_log_core][kl_device.nlog];
		e->v = v;
		e->cycles = c ? c->cycles : 0;
		e->cpu = c ? c->isslave : 2;
	}
	kl_device.nlog++;
	kl_device.loghash = (kl_device.loghash ^ v ^ (c ? c->cycles << 1 | c->isslave : 0)) * 16777619u;
}

static u8 FASTCALL dev_rb(SH2_struct *c, u8 *m, u32 a) { (void)m; return (u8)dev_load(c, a); }
static u16 FASTCALL dev_rw(SH2_struct *c, u8 *m, u32 a) { (void)m; return (u16)dev_load(c, a); }
static u32 FASTCALL dev_rl(SH2_struct *c, u8 *m, u32 a) { (void)m; return (u32)dev_load(c, a); }
static void FASTCALL dev_wb(SH2_struct *c, u8 *m, u32 a, u8 v) { (void)m; (void)a; dev_at(c); kl_device.last = v; }
static void FASTCALL dev_ww(SH2_struct *c, u8 *m, u32 a, u16 v) { (void)m; (void)a; dev_at(c); kl_device.last = v; }

static void FASTCALL dev_wl(SH2_struct *c, u8 *m, u32 a, u32 v)
{
	(void)m;
	dev_at(c);
	switch (a & 0xFF) {
	case KL_DEV_LATCH:
		kl_device.latch = v;
		break;
	case KL_DEV_DMAW:
		DMAMappedMemoryWriteWord(kl_device.latch, (u16)v);
		kl_device.latch += 2;
		break;
	case KL_DEV_DMAL:
		DMAMappedMemoryWriteLong(kl_device.latch, v);
		kl_device.latch += 4;
		break;
	case KL_DEV_ABUS:
		if (c)
			SH2UpdateABusAccess(c, 0);
		break;
	case KL_DEV_IRL:
		if (c)
			SH2IntcSetIrl(c, (u8)(v & 15), 0);
		break;
	case KL_DEV_IRLO:
		if (c)
			SH2IntcSetIrl(c->isslave ? MSH2 : SSH2, (u8)(v & 15), 0);
		break;
	case KL_DEV_NMI:
		if (c)
			SH2IntcSetNmi(c);
		break;
	case KL_DEV_LOG:
		dev_log(c, v);
		break;
	case KL_DEV_CUT:
		if (c) {
			const u32 t = c->target_cycles;
			kr_cut(c, KR_CUT_REG, v);
			kl_cuts += c->target_cycles != t;
		}
		break;
	default:
		kl_device.last = v;
	}
}

void kl_dev_on(void)
{
	if (ReadByteList[DEV_PAGE] != dev_rb) {
		o_rb = ReadByteList[DEV_PAGE]; o_rw = ReadWordList[DEV_PAGE]; o_rl = ReadLongList[DEV_PAGE];
		o_wb = WriteByteList[DEV_PAGE]; o_ww = WriteWordList[DEV_PAGE]; o_wl = WriteLongList[DEV_PAGE];
		o_crb = CacheReadByteList[DEV_PAGE]; o_crw = CacheReadWordList[DEV_PAGE]; o_crl = CacheReadLongList[DEV_PAGE];
		o_cwb = CacheWriteByteList[DEV_PAGE]; o_cww = CacheWriteWordList[DEV_PAGE]; o_cwl = CacheWriteLongList[DEV_PAGE];
	}
	ReadByteList[DEV_PAGE] = CacheReadByteList[DEV_PAGE] = dev_rb;
	ReadWordList[DEV_PAGE] = CacheReadWordList[DEV_PAGE] = dev_rw;
	ReadLongList[DEV_PAGE] = CacheReadLongList[DEV_PAGE] = dev_rl;
	WriteByteList[DEV_PAGE] = CacheWriteByteList[DEV_PAGE] = dev_wb;
	WriteWordList[DEV_PAGE] = CacheWriteWordList[DEV_PAGE] = dev_ww;
	WriteLongList[DEV_PAGE] = CacheWriteLongList[DEV_PAGE] = dev_wl;
	memset(&kl_device, 0, sizeof(kl_device));
}

int kl_dev_active(void)
{
	return ReadByteList[DEV_PAGE] == dev_rb;
}

int kl_log_cmp(u32 njit, u32 nint, char *d, unsigned size)
{
	u32 i;
	for (i = 0; i < KL_LOG && (i < njit || i < nint); i++) {
		const kl_logent *a = &kl_log[KRPPCU_JIT][i], *b = &kl_log[KRPPCU_INTERP][i];
		if (i < njit && i < nint && !memcmp(a, b, sizeof(*a)))
			continue;
		if (i >= njit || i >= nint)
			snprintf(d, size, "log[%u]=only_%s:%08x@%u", (unsigned)i, i < njit ? "jit" : "interp",
				 (unsigned)(i < njit ? a : b)->v, (unsigned)(i < njit ? a : b)->cycles);
		else
			snprintf(d, size, "log[%u]=%08x@%u/%u:%08x@%u/%u", (unsigned)i, (unsigned)a->v,
				 (unsigned)a->cycles, (unsigned)a->cpu, (unsigned)b->v, (unsigned)b->cycles, (unsigned)b->cpu);
		return 1;
	}
	if (njit == nint)
		return 0;
	snprintf(d, size, "log_entries=%u:%u", (unsigned)njit, (unsigned)nint);
	return 1;
}

void kl_dev_off(void)
{
	if (ReadByteList[DEV_PAGE] != dev_rb)
		return;
	ReadByteList[DEV_PAGE] = o_rb; ReadWordList[DEV_PAGE] = o_rw; ReadLongList[DEV_PAGE] = o_rl;
	WriteByteList[DEV_PAGE] = o_wb; WriteWordList[DEV_PAGE] = o_ww; WriteLongList[DEV_PAGE] = o_wl;
	CacheReadByteList[DEV_PAGE] = o_crb; CacheReadWordList[DEV_PAGE] = o_crw; CacheReadLongList[DEV_PAGE] = o_crl;
	CacheWriteByteList[DEV_PAGE] = o_cwb; CacheWriteWordList[DEV_PAGE] = o_cww; CacheWriteLongList[DEV_PAGE] = o_cwl;
}

//////////////////////////////////////////////////////////////////////////////
// runs

static u8 img_hw[0x100000], img_lw[0x100000];
static u32 img_row[2];
static kl_dev img_dev;
/* results [KRPPCU_INTERP / KRPPCU_JIT] */
static u8 res_hw[0x100000], res_lw[0x100000];	/* the interpreter's; the JIT run comes second: its Work RAM is compared in place */
static u32 res_row[2][2];
static kl_dev res_dev[2];
static SH2_struct res_m[2], res_s[2], keep_m, keep_s;
kl_tally kl_sum;

void kl_image(void)
{
	memcpy(img_hw, HighWram, sizeof(img_hw));
	memcpy(img_lw, LowWram, sizeof(img_lw));
	img_row[0] = lastHWRamBankCol;
	img_row[1] = lastLWRamBankCol;
	img_dev = kl_device;
}

static char jc_bad[120];   /* the first broken jump-cache entry of the JIT run */
int (*kl_slice_audit)(char *d, unsigned size);

int kl_jc_audit(char *d, unsigned size)
{
	u32 c, i;
	if (!krppc_cc_used)	/* nothing compiled yet: the tables are cleared with the first block */
		return 0;
	for (c = 0; c < 2; c++)
		for (i = 0; i < KRPPC_JC_N; i++) {
			const krppc_jc_ent *e = &krppc_jc[c][i];
			const krblk *b;
			if (KRPPC_JC_SLOT(e->pc) != i)
				continue;   /* clear */
			b = krblk_at(c ? SSH2 : MSH2, e->pc);
			if (b && !b->dead && b->cpu == c && (u32)(uintptr_t)b->code == e->code)
				continue;
			snprintf(d, size, "jump_cache:cpu%u:%08x:%s", (unsigned)c, (unsigned)e->pc,
				 !b ? "no_block" : b->dead ? "dead_block" : "other_code");
			return 1;
		}
	return 0;
}

static void exec_core(kl_run *run, int core)
{
	SH2Interface_struct *const jit = SH2Core;
	int i;

	if (core == KRPPCU_INTERP) {
		SH2Core = &SH2KronosInterpreter;
		kr_wn_filter = 0;
	}
	krppcu_core_init();   /* every table entry decode (JIT: page tags, pool, code area too) */
	memcpy(HighWram, img_hw, sizeof(img_hw));
	memcpy(LowWram, img_lw, sizeof(img_lw));
	lastHWRamBankCol = img_row[0];
	lastLWRamBankCol = img_row[1];
	kl_device = img_dev;
	kl_log_core = core;
	memcpy(MSH2, &run->m, sizeof(SH2_struct));
	if (run->two)
		memcpy(SSH2, &run->s, sizeof(SH2_struct));
	for (i = 0; i < run->slices; i++) {
		if (run->full)
			SH2Exec(MSH2, run->q[i]);
		else
			SH2Core->Exec(MSH2, run->q[i]);
		if (run->two && run->full)
			SH2Exec(SSH2, run->q[i]);
		else if (run->two)
			SH2Core->Exec(SSH2, run->q[i]);
		if (run->between)
			run->between(run, core, i);
		if (core == KRPPCU_JIT && !jc_bad[0] && !kl_jc_audit(jc_bad, sizeof(jc_bad)) && kl_slice_audit)
			kl_slice_audit(jc_bad, sizeof(jc_bad));
	}
	if (core == KRPPCU_INTERP) {
		memcpy(res_hw, HighWram, sizeof(img_hw));
		memcpy(res_lw, LowWram, sizeof(img_lw));
	}
	res_row[core][0] = lastHWRamBankCol;
	res_row[core][1] = lastLWRamBankCol;
	res_dev[core] = kl_device;
	memcpy(&res_m[core], MSH2, sizeof(SH2_struct));
	memcpy(&res_s[core], SSH2, sizeof(SH2_struct));
	if (core == KRPPCU_INTERP) {
		SH2Core = jit;
		kr_wn_filter = 1;
	} else {
		memcpy(run->jit, krppc_stats, sizeof(run->jit));
		memcpy(run->blk, krblk_stats, sizeof(run->blk));
		kl_sum.runs++;
		kl_sum.compiled += krppc_stats[KRPPC_ST_COMPILED];
		kl_sum.links += krppc_stats[KRPPC_ST_LINKS];
		kl_sum.unlinks += krppc_stats[KRPPC_ST_UNLINKS];
		kl_sum.ccfull += krppc_stats[KRPPC_ST_FLUSHES];
		kl_sum.deferred += krppc_stats[KRPPC_ST_DEFERRED];
		kl_sum.flushes += krblk_stats[KRBLK_ST_FLUSHES];
		kl_sum.discarded += krblk_stats[KRBLK_ST_DISCARDED];
		kl_sum.mismatch += krblk_stats[KRBLK_ST_PC_MISMATCH];
	}
}

static int ram_cmp(const u8 *a, const u8 *b, u32 top, char *d, unsigned size)
{
	u32 i;
	if (!memcmp(a, b, 0x100000))
		return 0;
	for (i = 0; a[i] == b[i]; i++)
		;
	i &= ~1u;
	snprintf(d, size, "mem=0x%08x:%04x:%04x", (unsigned)(top | i), T2ReadWord((u8 *)a, i), T2ReadWord((u8 *)b, i));
	return 1;
}

int kl_diff(struct krppcu_res *r, kl_run *run, const char *what)
{
	char d[160], c[140];
	int bad = 1;

	memcpy(&keep_m, MSH2, sizeof(SH2_struct));
	memcpy(&keep_s, SSH2, sizeof(SH2_struct));
	krppcu_progress++;
	snprintf(krppcu_where, sizeof(krppcu_where), "%s interp", what);
	exec_core(run, KRPPCU_INTERP);
	snprintf(krppcu_where, sizeof(krppcu_where), "%s jit", what);
	jc_bad[0] = 0;
	exec_core(run, KRPPCU_JIT);
	r->n++;
	if (jc_bad[0])
		krppcu_fail(r, "%s %s", what, jc_bad);
	if (kl_dev_active() && kl_log_cmp(res_dev[KRPPCU_JIT].nlog, res_dev[KRPPCU_INTERP].nlog, d, sizeof(d)))
		;	/* first: it names the instruction */
	else if (krppcu_ctx_cmp(&res_m[KRPPCU_JIT], &res_m[KRPPCU_INTERP], c, sizeof(c)))
		snprintf(d, sizeof(d), "master:%s", c);
	else if (run->two && krppcu_ctx_cmp(&res_s[KRPPCU_JIT], &res_s[KRPPCU_INTERP], c, sizeof(c)))
		snprintf(d, sizeof(d), "slave:%s", c);
	else if (ram_cmp(HighWram, res_hw, 0x06000000u, d, sizeof(d)) ||
		 ram_cmp(LowWram, res_lw, 0x00200000u, d, sizeof(d)))
		;
	else if (memcmp(res_row[KRPPCU_JIT], res_row[KRPPCU_INTERP], sizeof(res_row[0])))
		snprintf(d, sizeof(d), "rows=%x/%x:%x/%x", (unsigned)res_row[1][0], (unsigned)res_row[1][1],
			 (unsigned)res_row[0][0], (unsigned)res_row[0][1]);
	else if (memcmp(&res_dev[KRPPCU_JIT], &res_dev[KRPPCU_INTERP], sizeof(kl_dev)))
		snprintf(d, sizeof(d), "device=%x/%x:%x/%x", (unsigned)res_dev[1].latch, (unsigned)res_dev[1].loads,
			 (unsigned)res_dev[0].latch, (unsigned)res_dev[0].loads);
	else
		bad = 0;
	if (bad)
		krppcu_fail(r, "%s jit:interp %s", what, d);
	memcpy(MSH2, &keep_m, sizeof(SH2_struct));
	memcpy(SSH2, &keep_s, sizeof(SH2_struct));
	return bad;
}

void kl_tally_reset(void)
{
	memset(&kl_sum, 0, sizeof(kl_sum));
}

void kl_tally_note(struct krppcu_res *r)
{
	krppcu_note(r, "runs=%llu compiled=%llu links=%llu unlinks=%llu deferred=%llu discarded=%llu ccfull=%llu "
		    "flushes=%llu pc_mismatch=%llu linking=%s",
		    (unsigned long long)kl_sum.runs, (unsigned long long)kl_sum.compiled,
		    (unsigned long long)kl_sum.links, (unsigned long long)kl_sum.unlinks,
		    (unsigned long long)kl_sum.deferred, (unsigned long long)kl_sum.discarded,
		    (unsigned long long)kl_sum.ccfull, (unsigned long long)kl_sum.flushes,
		    (unsigned long long)kl_sum.mismatch, kl_linking() ? "on" : "off");
}

void kl_quanta(kl_run *run, krppcu_rng *g, int slices)
{
	int i;
	run->slices = slices < KL_SLICES ? slices : KL_SLICES;
	for (i = 0; i < run->slices; i++) {
		const u32 x = krppcu_rnd(g);
		run->q[i] = (x & 3) == 0 ? 1 + (x >> 8) % 8 : (x & 3) == 1 ? 9 + (x >> 8) % 56 : 100 + (x >> 8) % 900;
	}
}

static void start_ctx(SH2_struct *c, const SH2_struct *from, u32 pc, u32 sp)
{
	memcpy(c, from, sizeof(*c));
	memset(&c->regs, 0, sizeof(c->regs));
	c->regs.PC = pc;
	c->regs.SR.all = 0xF0;   /* interrupts masked */
	c->regs.R[15] = sp;
	c->regs.VBR = 0x06000000u;
	c->cycles = 0;
	c->target_cycles = 0;
	c->doNotInterrupt = 0;
	c->isAccessingCPUBUS = 0;
	c->isBlocked = 0;
	c->isDelayed = 0;
	c->isSleeping = 0;
	c->interruptReturnAddress = 0;
	c->branchDepth = 0;
}

void kl_start(kl_run *run, u32 pc_m, u32 pc_s)
{
	start_ctx(&run->m, MSH2, pc_m, 0x060FF000u);
	start_ctx(&run->s, SSH2, pc_s, 0x060FE000u);
}

/* two blocks that jump to each other: a link is made when the build links */
int kl_linking(void)
{
	static int known = -1;
	static const u16 ring[6] = { 0x7101, 0xA000, 0x0009, 0x7201, 0xAFFA, 0x0009 };   /* add #1,R1; bra +0; nop; add #1,R2; bra -6; nop */
	const u32 at = 0x06008000u;
	u16 old[6];
	SH2_struct keep;
	int i;

	if (known >= 0)
		return known;
	memcpy(&keep, MSH2, sizeof(keep));
	for (i = 0; i < 6; i++) {
		old[i] = T2ReadWord(HighWram, (at & 0xFFFFF) + 2 * i);
		T2WriteWord(HighWram, (at & 0xFFFFF) + 2 * i, ring[i]);
	}
	SH2Core->Init();
	start_ctx(MSH2, &keep, at, 0x060FF000u);
	SH2Core->Exec(MSH2, 2000);
	known = krppc_stats[KRPPC_ST_LINKS] > 0;
	for (i = 0; i < 6; i++)
		T2WriteWord(HighWram, (at & 0xFFFFF) + 2 * i, old[i]);
	memcpy(MSH2, &keep, sizeof(keep));
	SH2Core->Init();
	return known;
}

void kl_pool(unsigned n)
{
	static const u16 nops[2] = { 0x0009, 0x0009 };
	SH2_struct keep;
	u16 old[2];

	if (krblk_pool_blocks == n && krblk_pool_base(NULL))
		return;
	memcpy(&keep, MSH2, sizeof(keep));
	old[0] = T2ReadWord(HighWram, KRPPCU_PC & 0xFFFFF);
	old[1] = T2ReadWord(HighWram, (KRPPCU_PC & 0xFFFFF) + 2);
	SH2Core->DeInit();   /* the tables and the pool freed */
	krblk_pool_blocks = n;
	SH2Core->Init();
	krppcu_put_words(KRPPCU_PC, nops, 2);   /* the pool is made by the first lookup (krppcu_env_init) */
	start_ctx(MSH2, &keep, KRPPCU_PC, 0x060FF000u);
	SH2Core->Exec(MSH2, 1);
	krppcu_put_words(KRPPCU_PC, old, 2);
	memcpy(MSH2, &keep, sizeof(keep));
	SH2Core->Init();
}

#ifdef __wut__
static void *(*other_fn)(void *);
static int other_main(int argc, const char **argv)
{
	(void)argc;
	other_fn((void *)argv);
	return 0;
}
void kl_other_thread(void *(*fn)(void *), void *arg)
{
	static OSThread th;
	static u8 stack[64 * 1024] __attribute__((aligned(16)));
	const int core = OSGetCodegenCore() == 0 ? 1 : 0;
	other_fn = fn;
	if (OSCreateThread(&th, other_main, 0, (char *)arg, stack + sizeof(stack), sizeof(stack), 16,
			   (OSThreadAttributes)(1u << core))) {
		OSResumeThread(&th);
		OSJoinThread(&th, NULL);
	}
}
#else
void kl_other_thread(void *(*fn)(void *), void *arg)
{
	pthread_t th;
	if (pthread_create(&th, NULL, fn, arg) == 0)
		pthread_join(th, NULL);
}
#endif
