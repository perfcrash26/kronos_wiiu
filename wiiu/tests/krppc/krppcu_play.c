/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: playback of what reached the SH-2s from outside (krppcu_play.h, wiiu/measure/krplay.h).
 *   P2a  a log replayed on the interpreter is the log
 *   P2b  replayed on the recompiler too, with the jump cache and without
 * The logs are made here by a small program for both CPUs on the test device, on the recompiler and on the interpreter (the
 * two logs must be the same bytes): loads and stores of every size, DMA writes into data and into the running code,
 * interrupts raised by a store and by a load for either CPU, the input capture of the master, and between slices interrupts, NMI
 * and DMA; every other log with slices ended early by the span scheduler's watched stores (kr_cut). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu_play.h"
#include "krppcu_loop.h"
#include "krplay.h"
#include "krppc.h"
#include "krsched.h"
#include "memory.h"
#include "scu.h"
#include "sh2int_kronos.h"

#if KR_MEASURE
extern int kr_wn_filter;
void SH2IntcSetIrl(SH2_struct *sh, u8 irl, u8 d);
void SH2IntcSetNmi(SH2_struct *sh);

//////////////////////////////////////////////////////////////////////////////
// the player

static const uint8_t *at, *end;
static krppcu_play_stats ps;
static char *diff;
static unsigned diff_size;
static int bad;
static SH2_struct *running;
void (*krppcu_play_value)(int write, uint32_t v);
void (*krppcu_play_slice)(SH2_struct *sh, int begin);

static void differs(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void differs(const char *fmt, ...)
{
	va_list ap;
	int n;
	if (bad++)
		return;
	n = snprintf(diff, diff_size, "slice=%u access=%u ", (unsigned)ps.slices, (unsigned)(ps.reads + ps.writes));
	va_start(ap, fmt);
	if (n > 0 && (unsigned)n < diff_size)
		vsnprintf(diff + n, diff_size - (unsigned)n, fmt, ap);
	va_end(ap);
}

static int have(uint32_t n)
{
	if ((size_t)(end - at) >= n)
		return 1;
	differs("log_ends_early");
	at = end;
	return 0;
}

static u32 get(int bytes)
{
	u32 v = 0;
	if (!have((uint32_t)bytes))
		return 0;
	while (bytes--)
		v = v << 8 | *at++;
	return v;
}

static SH2_struct *ctx(u32 c) { return c ? SSH2 : MSH2; }

/* a field set from outside. interruptReturnAddress comes with the interpreter's hook, outside the struct; the functions that set
   it change other fields, which the log has by itself */
static void set_field(SH2_struct *sh, unsigned f, u32 v)
{
	static SH2_struct keep;

	if (f == krplay_f_ira && v != sh->interruptReturnAddress) {
		memcpy(&keep, sh, sizeof(keep));
		if (v) {
			sh->regs.PC = v;
			SH2KronosUpdateInterruptReturnHandling(sh);
		} else
			SH2Core->Reset(sh);
		memcpy(sh, &keep, sizeof(keep));
	}
	krplay_set(sh, f, v);
}

/* what the outside did here: the records up to the next access or slice */
static void effects(void)
{
	while (!bad && at < end) {
		const u32 tag = *at, c = tag >> 4 & 1;
		u32 a, n, i;
		switch (tag & 15) {
		case KRPLAY_MEM:
			at++;
			a = get(4);
			n = get(4);
			if (a > 0x100000 || n > 0x100000 - a || !have(n)) {
				differs("bad_record");
				return;
			}
			for (i = 0; i < n; i++)
				T2WriteByte(c ? LowWram : HighWram, a + i, at[i]);
			at += n;
			ps.ram += n;
			SH2WriteNotify(MSH2, (c ? 0x00200000u : 0x06000000u) | a, n);
			break;
		case KRPLAY_STATE:
			at++;
			for (n = get(1); n && !bad; n--) {
				const u32 f = get(1), v = get(4);
				if (f >= krplay_nfields)
					differs("bad_record");
				else {
					if (!c && krplay_fields[f].off == offsetof(SH2_struct, cycles) && !v)
						ps.frames++;
					set_field(ctx(c), f, v);
				}
			}
			break;
		case KRPLAY_ROWS:
			at++;
			lastHWRamBankCol = get(4);
			lastLWRamBankCol = get(4);
			break;
		case KRPLAY_INT:
			at++;
			ps.ints++;
			if (SH2Core->notifyInterrupt)
				SH2Core->notifyInterrupt(ctx(c));
			break;
		default:
			return;
		}
	}
}

static const char *const rec_name[] = { "eof", "slice", "slice_end", "read", "write", "mem", "state", "rows", "int", "hash" };

/* an access of the core: the log's next record */
static uint32_t play_access(int write, int size, uint32_t addr, uint32_t v)
{
	const u32 want = (write ? KRPLAY_WRITE : KRPLAY_READ) | (u32)(running->isslave ? 1 : 0) << 4 | (u32)size << 5;
	const char *const op = write ? "write" : "read";
	const int bytes = 1 << size;
	u32 tag, a, t, d;

	if (bad)
		return 0;
	write ? ps.writes++ : ps.reads++;
	if ((addr >> 16 & 0xFFF) < 0x010) {
		differs("cpu%d %s.%d@%08x bios_in_a_log_without", running->isslave ? 1 : 0, op, bytes, (unsigned)addr);
		return 0;
	}
	if (!have(1))
		return 0;
	tag = *at;
	if (tag != want) {
		differs("cpu%d %s.%d@%08x cyc=%u:log=cpu%u:%s.%d", running->isslave ? 1 : 0, op, bytes, (unsigned)addr,
			(unsigned)running->cycles, (unsigned)(tag >> 4 & 1),
			(tag & 15) <= KRPLAY_HASH ? rec_name[tag & 15] : "?", 1 << (tag >> 5));
		return 0;
	}
	at++;
	a = get(4);
	t = get(4);
	d = get(bytes);
	if (a != addr || t != running->cycles || (write && d != v)) {
		differs("cpu%d %s.%d@%08x cyc=%u v=%x:log=%08x cyc=%u v=%x", running->isslave ? 1 : 0, op, bytes,
			(unsigned)addr, (unsigned)running->cycles, (unsigned)v, (unsigned)a, (unsigned)t, (unsigned)d);
		return 0;
	}
	if (krppcu_play_value)
		krppcu_play_value(write, d);
	effects();
	return d;
}

static void load_ram(u8 *m)
{
	u32 i = 0;
	memset(m, 0, 0x100000);
	while (i < 0x100000 && !bad) {
		const u32 z = get(4), n = get(4);
		u32 k;
		if (z > 0x100000 - i || n > 0x100000 - i - z || !(z | n) || !have(n)) {
			differs("bad_start_state");
			return;
		}
		i += z;
		for (k = 0; k < n; k++)
			T2WriteByte(m, i + k, at[k]);
		at += n;
		i += n;
	}
}

static void load_start(void)
{
	unsigned c, i;
	u32 hash;
	if (get(4) != KRPLAY_MAGIC || get(4) != KRPLAY_VERSION || get(4) != krplay_layout()) {
		differs("not_a_log_of_this_version");
		return;
	}
	if (!(hash = get(4)))			/* an own program: the player refuses an access to the ROM */
		krplay_nobios = 1;
	else if (hash != krplay_bios_hash()) {	/* the ROM is not in the log: the caller loads it */
		differs("recorded_with_another_bios");
		return;
	}
	for (c = 0; c < 2; c++) {
		SH2_struct *sh = ctx(c);
		memcpy(sh, &krppcu_ctx0[c], sizeof(*sh));
		for (i = 0; i < krplay_nfields; i++)
			set_field(sh, i, get(4));
		for (i = 0; i < 0x100; i++)
			sh->AddressArray[i] = get(4);
		for (i = 0; i < 0x1000; i++)
			sh->DataArray[i] = (u8)get(1);
	}
	lastHWRamBankCol = get(4);
	lastLWRamBankCol = get(4);
	load_ram(HighWram);
	load_ram(LowWram);
}

static void one_slice(u32 tag)
{
	SH2_struct *sh = ctx(tag >> 4 & 1);
	const u32 budget = get(4);
	u32 cyc, pc, h;

	if (bad)
		return;
	running = sh;
	if (krppcu_play_slice)
		krppcu_play_slice(sh, 1);
	SH2Exec(sh, budget);
	if (krppcu_play_slice)
		krppcu_play_slice(sh, 0);
	krppcu_progress++;
	if (bad || !have(1))
		return;
	if (*at != (KRPLAY_STOP | (tag & 0x10))) {
		differs("cpu%u slice_end cyc=%u:log=cpu%u:%s", (unsigned)(tag >> 4 & 1), (unsigned)sh->cycles,
			(unsigned)(*at >> 4 & 1), (*at & 15) <= KRPLAY_HASH ? rec_name[*at & 15] : "?");
		return;
	}
	at++;
	cyc = get(4);
	pc = get(4);
	h = get(4);
	if (cyc != sh->cycles || pc != sh->regs.PC)
		differs("cpu%u slice_end cyc=%u pc=%08x:log=%u %08x", (unsigned)(tag >> 4 & 1), (unsigned)sh->cycles,
			(unsigned)sh->regs.PC, (unsigned)cyc, (unsigned)pc);
	else if (h != krplay_state_hash(sh))
		differs("cpu%u slice_end cyc=%u pc=%08x state_hash", (unsigned)(tag >> 4 & 1), (unsigned)cyc, (unsigned)pc);
	else if (krplay_nobios && (pc >> 16 & 0xFFF) < 0x010)
		differs("cpu%u slice_end pc=%08x bios_in_a_log_without", (unsigned)(tag >> 4 & 1), (unsigned)pc);
	ps.slices++;
}

int krppcu_play(const uint8_t *log, uint32_t size, int core, krppcu_play_stats *st, char *d, unsigned dsize)
{
	SH2Interface_struct *const jit = SH2Core;
	int done = 0;

	at = log;
	end = log + size;
	memset(&ps, 0, sizeof(ps));
	diff = d;
	diff_size = dsize;
	d[0] = 0;
	bad = 0;
	if (core == KRPPCU_INTERP) {
		SH2Core = &SH2KronosInterpreter;
		kr_wn_filter = 0;
	}
	if (!ScuRegs)	/* an interrupt taken by its SCU vector is acknowledged there */
		ScuInit();
	krppcu_core_init();
	load_start();
	krplay_access = play_access;
	if (!bad && krplay_lists_set(1) != 0)
		differs("no_memory");
	while (!bad && !done && have(1)) {
		const u32 tag = *at;
		switch (tag & 15) {
		case KRPLAY_SLICE:
			at++;
			one_slice(tag);
			break;
		case KRPLAY_HASH:
			at++;
			ps.hashes++;
			if (get(4) != krplay_ram_hash())
				differs("work_ram_hash");
			break;
		case KRPLAY_EOF:
			done = 1;
			break;
		case KRPLAY_MEM: case KRPLAY_STATE: case KRPLAY_ROWS: case KRPLAY_INT:
			effects();
			break;
		default:
			differs("log=cpu%u:%s.%d@%02x%02x%02x%02x the core did not make it", (unsigned)(tag >> 4 & 1),
				(tag & 15) < KRPLAY_HASH ? rec_name[tag & 15] : "?", 1 << (tag >> 5), end - at > 4 ? at[1] : 0,
				end - at > 4 ? at[2] : 0, end - at > 4 ? at[3] : 0, end - at > 4 ? at[4] : 0);
		}
	}
	krplay_lists_restore();
	krplay_nobios = 0;
	if (core == KRPPCU_INTERP) {
		SH2Core = jit;
		kr_wn_filter = 1;
	}
	if (st)
		*st = ps;
	return bad != 0;
}

//////////////////////////////////////////////////////////////////////////////
// the cases

#define CODE_AT 0x06010000u	/* the master's program, the slave's 64 KB on */
#define DATA_AT 0x060A0000u		/* the DMA's data, 64 KB each; the pages the slave watches with cuts */
#define VBR_AT 0x060F0000u
#define LOG_BYTES (2u << 20)
enum { L_LOOP, L_SUB, L_PATCH, L_HANDLER };

static u32 patch_at[2], handler_at[2];

/* one CPU's program: a loop over the device and Work RAM; the subroutine's second word is rewritten by the DMA */
static void program(u32 cpu)
{
	static kla a;
	int i;
	kla_init(&a, CODE_AT + cpu * 0x10000);
	kla_label(&a, L_LOOP);
	kla_w(&a, SH_MOVLL(1, 0));		/* R0 = the device's counter */
	kla_w(&a, SH_ADD(0, 10));
	kla_w(&a, SH_MOVLS(2, 1));		/* latch = data */
	kla_w(&a, SH_MOVLS(10, 5));		/* 4 bytes of DMA into it */
	kla_w(&a, SH_MOVLS(0, 4));		/* 2 more */
	kla_w(&a, SH_MOVLL(2, 0));		/* ... read back */
	kla_w(&a, SH_ADD(0, 10));
	kla_w(&a, SH_MOVBL(1, 0));
	kla_w(&a, SH_MOVWL(1, 11));
	kla_w(&a, SH_ADD(11, 10));
	kla_w(&a, SH_MOVBS(10, 9));		/* stores of each size: watched Work RAM, then the device */
	kla_w(&a, SH_MOVWS(10, 9));
	kla_w(&a, SH_MOVLS(10, 9));
	kla_w(&a, SH_MOVBS(10, 8));
	kla_w(&a, SH_MOVWS(10, 8));
	kla_w(&a, SH_MOVLS(10, 8));		/* (its log) */
	kla_br(&a, SH_BSR, L_SUB);
	kla_w(&a, SH_ADDI(1, 3));
	kla_w(&a, SH_MOVLS(3, 6));		/* an interrupt for this CPU, level = the count's low bits */
	kla_w(&a, SH_ADD(3, 10));
	kla_w(&a, SH_MOVLS(10, 7));		/* for the other one */
	kla_w(&a, SH_MOVWS(10, 13));		/* the master's input capture */
	kla_w(&a, SH_MOVLS(12, 1));		/* latch = the subroutine's second word */
	kla_w(&a, SH_MOV(3, 0));
	kla_w(&a, 0xC93F);			/* and #63,R0 */
	kla_w(&a, SH_ADD(14, 0));		/* add #n,R10 */
	kla_w(&a, SH_MOVLS(0, 4));
	kla_br(&a, SH_BRA, L_LOOP);
	kla_w(&a, SH_ADDI(3, 10));
	kla_label(&a, L_SUB);
	kla_w(&a, SH_ADDI(1, 10));
	kla_label(&a, L_PATCH);
	kla_w(&a, SH_ADDI(0, 10));
	kla_w(&a, SH_RTS);
	kla_w(&a, SH_MOVLL(1, 11));		/* a device read in a delay slot */
	kla_label(&a, L_HANDLER);
	kla_w(&a, SH_MOVLL(1, 11));
	kla_w(&a, SH_ADD(11, 10));
	kla_w(&a, SH_MOVLS(10, 8));
	kla_w(&a, 0x002B);			/* rte */
	kla_w(&a, SH_ADDI(5, 10));
	kla_end(&a);
	kla_put(&a);
	patch_at[cpu] = kla_at(&a, L_PATCH);
	handler_at[cpu] = kla_at(&a, L_HANDLER);
	for (i = 0; i < 0x100; i++)
		T2WriteLong(HighWram, (VBR_AT + cpu * 0x1000 + 4u * (u32)i) & 0xFFFFF, handler_at[cpu]);
}

static void start_regs(SH2_struct *sh, u32 cpu, krppcu_rng *g)
{
	int i;
	memcpy(sh, &krppcu_ctx0[cpu], sizeof(*sh));
	for (i = 0; i < 16; i++)
		sh->regs.R[i] = 0;
	sh->regs.R[1] = KL_DEV + KL_DEV_LATCH;
	sh->regs.R[2] = DATA_AT + cpu * 0x10000 + (krppcu_rnd(g) & 0x7FC);
	sh->regs.R[3] = krppcu_rnd(g) & 0xFF;
	sh->regs.R[4] = KL_DEV + KL_DEV_DMAW;
	sh->regs.R[5] = KL_DEV + KL_DEV_DMAL;
	sh->regs.R[6] = KL_DEV + KL_DEV_IRL;
	sh->regs.R[7] = KL_DEV + KL_DEV_IRLO;
	sh->regs.R[8] = KL_DEV + KL_DEV_LOG;
	sh->regs.R[9] = DATA_AT + cpu * 0x10000 + 0x1000 + (krppcu_rnd(g) & 0x7FC);
	sh->regs.R[10] = krppcu_rnd(g);
	sh->regs.R[12] = patch_at[cpu];
	sh->regs.R[13] = 0x21800000u;
	sh->regs.R[14] = 0x7A00;
	sh->regs.R[15] = 0x060E0000u + cpu * 0x8000;
	sh->regs.SR.all = krppcu_rnd(g) & 0x30;
	sh->regs.VBR = VBR_AT + cpu * 0x1000;
	sh->regs.PC = CODE_AT + cpu * 0x10000;
	sh->cycles = 0;
	sh->onchip.TIER = 0x80;			/* the input capture interrupt, level 9 */
	sh->onchip.IPRB = 0x900;
	sh->onchip.VCRC = 0x6060;
}

/* between two slices: nothing half of the time */
static void outside(krppcu_rng *g)
{
	SH2_struct *sh = ctx(krppcu_rnd(g) & 1);
	const u32 c = krppcu_rnd(g) & 1;
	switch (krppcu_rnd(g) % 11) {
	case 0: SH2IntcSetIrl(sh, (u8)(1 + krppcu_rnd(g) % 15), 0); break;
	case 1: SH2IntcSetNmi(sh); break;
	case 2: DMAMappedMemoryWriteWord(patch_at[c], (u16)(0x7A00 | (krppcu_rnd(g) & 0xFF))); break;
	case 3: DMAMappedMemoryWriteLong(DATA_AT + c * 0x10000 + (krppcu_rnd(g) & 0x7FC), krppcu_rnd(g)); break;
	case 4: T2WriteLong(LowWram, 0x100 + (krppcu_rnd(g) & 0x1FC), krppcu_rnd(g));	/* written, then told of */
		SH2WriteNotify(MSH2, 0x00200100u, 0x200); break;
	case 5: SH2SetCPUConcurrency(sh, A_BUS_ACCESS);	/* an interrupt while an SCU DMA blocks the CPU: the core, told of it, sets the
							   bus flag, the end of the DMA clears it */
		SH2IntcSetIrl(sh, (u8)(1 + krppcu_rnd(g) % 15), 0);
		SH2ClearCPUConcurrency(sh, A_BUS_ACCESS); break;
	}
}

static char rep[320];
static void keep_line(const char *s) { snprintf(rep, sizeof(rep), "%s", s); }

/* the program on a core, recorded: the log's length (0: none) */
static uint32_t record(int core, uint32_t seed, int cuts, uint8_t *to, char *line)
{
	SH2Interface_struct *const jit = SH2Core;
	static const u32 range[4] = { 8, 64, 200, 900 };
	krppcu_rng g;
	int i;

	krppcu_rng_seed(&g, seed);
	if (core == KRPPCU_INTERP) {
		SH2Core = &SH2KronosInterpreter;
		kr_wn_filter = 0;
	}
	krppcu_core_init();
	memset(HighWram, 0, 0x100000);
	memset(LowWram, 0, 0x100000);
	lastHWRamBankCol = lastLWRamBankCol = 0;
	memset(&kl_device, 0, sizeof(kl_device));
	program(0);
	program(1);
	start_regs(MSH2, 0, &g);
	start_regs(SSH2, 1, &g);
	if (cuts) {
		for (i = 0; i < 0x2000; i += 0x100)
			krblk_watch_page(1, DATA_AT + (u32)i);
		kr_sched = 2;
	}
	krplay_hash_every = 16;
	krplay_mem(to, LOG_BYTES);
	for (i = 0; i < 120; i++) {
		const u32 q = 1 + krppcu_rnd(&g) % range[krppcu_rnd(&g) & 3];
		kr_cut_armed = cuts ? 2 : 0;
		SH2Exec(MSH2, q);
		kr_cut_armed = 0;
		SH2Exec(SSH2, q);
		outside(&g);
	}
	kr_sched = 0;
	rep[0] = 0;
	if (krplay_report("P2", keep_line))
		krplay_used = 0;
	snprintf(line, sizeof(rep), "%s", rep);
	krplay_hash_every = 4096;
	if (core == KRPPCU_INTERP) {
		SH2Core = jit;
		kr_wn_filter = 1;
	}
	return krplay_used;
}

uint32_t krppcu_record(int core, const u8 *high, const u8 *low, const SH2_struct *m, const SH2_struct *s, const u32 *q,
		       int slices, void (*between)(int i), uint8_t *to, uint32_t max)
{
	SH2Interface_struct *const jit = SH2Core;
	int i;

	if (core == KRPPCU_INTERP) {
		SH2Core = &SH2KronosInterpreter;
		kr_wn_filter = 0;
	}
	krppcu_core_init();
	memcpy(HighWram, high, 0x100000);
	memcpy(LowWram, low, 0x100000);
	lastHWRamBankCol = lastLWRamBankCol = 0;
	memset(&kl_device, 0, sizeof(kl_device));
	memcpy(MSH2, m, sizeof(SH2_struct));
	memcpy(SSH2, s, sizeof(SH2_struct));
	krplay_hash_every = 16;
	krplay_mem(to, max);
	for (i = 0; i < slices; i++) {
		SH2Exec(MSH2, q[i]);
		SH2Exec(SSH2, q[i]);
		if (between)
			between(i);
	}
	if (krplay_report("F4Lf", keep_line))
		krplay_used = 0;
	krplay_hash_every = 4096;
	if (core == KRPPCU_INTERP) {
		SH2Core = jit;
		kr_wn_filter = 1;
	}
	return krplay_used;
}

static uint8_t *log_jit, *log_int;

static void play_case(struct krppcu_res *r, uint32_t seed, int jit)
{
	static SH2_struct keep[2];
	krppcu_play_stats st, sum;
	char d[200], line[320];
	const int jc = krppc_jump_cache;
	unsigned t, cuts = 0, biggest = 0;
	uint32_t n, m;
	int v;

	memset(&sum, 0, sizeof(sum));
	if (!(log_jit = malloc(LOG_BYTES)) || !(log_int = malloc(LOG_BYTES))) {
		free(log_jit);
		r->skip = "no_memory";
		return;
	}
	memcpy(&keep[0], MSH2, sizeof(keep[0]));
	memcpy(&keep[1], SSH2, sizeof(keep[1]));
	kl_dev_on();
	for (t = 0; t < krppcu_seeds * krppcu_n(8); t++) {
		const char *p;
		snprintf(krppcu_where, sizeof(krppcu_where), "P2 record t=%u", t);
		n = record(KRPPCU_JIT, seed + t, (int)(t & 1), log_jit, line);
		if ((p = strstr(line, " cuts=")))
			cuts += (unsigned)atoi(p + 6);
		m = record(KRPPCU_INTERP, seed + t, (int)(t & 1), log_int, line);
		r->n++;
		if (!n || !m) {
			krppcu_fail(r, "t=%u not_recorded %s", t, line);
			continue;
		}
		if (n != m || memcmp(log_jit, log_int, n)) {
			uint32_t i;
			for (i = 0; i < n && i < m && log_jit[i] == log_int[i]; i++)
				;
			krppcu_fail(r, "t=%u logs_of_the_two_cores_differ at=%u size=%u:%u", t, (unsigned)i, (unsigned)n, (unsigned)m);
		}
		if (n > biggest)
			biggest = n;
		for (v = 0; v < (jit ? 2 : 1); v++) {
			snprintf(krppcu_where, sizeof(krppcu_where), "P2 play t=%u jit=%d jc=%d", t, jit, v == 0);
			if (jit)
				krppc_jump_cache = v == 0;
			r->n++;
			if (krppcu_play(log_int, m, jit ? KRPPCU_JIT : KRPPCU_INTERP, &st, d, sizeof(d)))
				krppcu_fail(r, "t=%u cuts=%u jc=%d core:log %s", t, t & 1, v == 0, d);
			krppc_jump_cache = jc;
			sum.slices += st.slices;
			sum.reads += st.reads;
			sum.writes += st.writes;
			sum.ints += st.ints;
			sum.ram += st.ram;
			sum.hashes += st.hashes;
		}
	}
	if (!cuts || !sum.ints || !sum.ram)
		krppcu_fail(r, "nothing_of_a_kind cuts=%u ints=%u ram=%u", cuts, (unsigned)sum.ints, (unsigned)sum.ram);
	kl_dev_off();
	free(log_jit);
	free(log_int);
	krppcu_core_init();
	memcpy(MSH2, &keep[0], sizeof(keep[0]));
	memcpy(SSH2, &keep[1], sizeof(keep[1]));
	krppcu_note(r, "slices=%u reads=%u writes=%u ints=%u ram_bytes=%u hashes=%u cuts=%u biggest_log=%u", (unsigned)sum.slices,
		    (unsigned)sum.reads, (unsigned)sum.writes, (unsigned)sum.ints, (unsigned)sum.ram, (unsigned)sum.hashes, cuts, biggest);
}

void krppcu_P2a(struct krppcu_res *r, uint32_t seed) { play_case(r, seed, 0); }
void krppcu_P2b(struct krppcu_res *r, uint32_t seed) { play_case(r, seed, 1); }

#else

void krppcu_P2a(struct krppcu_res *r, uint32_t seed) { (void)seed; r->skip = "built_without_the_measurement"; }
void krppcu_P2b(struct krppcu_res *r, uint32_t seed) { (void)seed; r->skip = "built_without_the_measurement"; }
uint32_t krppcu_record(int core, const u8 *high, const u8 *low, const SH2_struct *m, const SH2_struct *s, const u32 *q,
		       int slices, void (*between)(int i), uint8_t *to, uint32_t max)
{
	(void)core; (void)high; (void)low; (void)m; (void)s; (void)q; (void)slices; (void)between; (void)to; (void)max;
	return 0;
}

#endif
