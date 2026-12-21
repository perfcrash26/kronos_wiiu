/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: the recorder, and what the player shares with it: see krplay.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "krhooks.h"
#include "krplay.h"
#include "krprog.h"

int SH2GetBlockable(const SH2_struct *context);	/* sh2core.c */
void SH2SetBlockable(SH2_struct *context, int on);

int krplay_on, krplay_nobios;
void (*krplay_first)(void);
uint32_t krplay_used;
unsigned krplay_hash_every = 4096;

//////////////////////////////////////////////////////////////////////////////
// the fields

#define F(f) { offsetof(SH2_struct, f), sizeof(((SH2_struct *)0)->f) }
const krplay_field krplay_fields[] = {
	F(interruptReturnAddress),	/* krplay_f_ira */
	{ 0, 0 },	/* not a field: which run function SH2Exec calls, the one that can be blocked or the plain one (a reset puts the plain one
		   in and leaves blockingMask) */
	F(blockingMask),
	F(regs.R[0]), F(regs.R[1]), F(regs.R[2]), F(regs.R[3]), F(regs.R[4]), F(regs.R[5]), F(regs.R[6]), F(regs.R[7]),
	F(regs.R[8]), F(regs.R[9]), F(regs.R[10]), F(regs.R[11]), F(regs.R[12]), F(regs.R[13]), F(regs.R[14]), F(regs.R[15]),
	F(regs.SR.all), F(regs.GBR), F(regs.VBR), F(regs.MACH), F(regs.MACL), F(regs.PR), F(regs.PC),
	F(cycles), F(target_cycles),	/* target_cycles: 0 between slices */
	F(isAccessingCPUBUS), F(isAccessingVram), F(isBlocked), F(isSleeping), F(branchDepth), F(isDelayed),
	F(intc.nmi), F(intc.d), F(intc.irl), F(intVector), F(intPriority), F(itTriggerCycles),
	F(frc.leftover), F(frc.shift), F(wdt.isenable), F(wdt.isinterval), F(wdt.leftover), F(wdt.shift),
	F(frtcycles), F(wdtcycles), F(divcycles), F(cycleFrac), F(cycleLost), F(dma_ch0.copy_clock), F(dma_ch1.copy_clock),
	F(BUPTableAddr),
	F(onchip.SMR), F(onchip.BRR), F(onchip.SCR), F(onchip.TDR), F(onchip.SSR), F(onchip.RDR), F(onchip.TIER),
	F(onchip.FTCSR), F(onchip.FTCSRM), F(onchip.FRC), F(onchip.OCRA), F(onchip.OCRB), F(onchip.TCR), F(onchip.TOCR),
	F(onchip.FICR), F(onchip.IPRB), F(onchip.VCRA), F(onchip.VCRB), F(onchip.VCRC), F(onchip.VCRD), F(onchip.DRCR0),
	F(onchip.DRCR1), F(onchip.WTCSR), F(onchip.WTCSRM), F(onchip.WTCNT), F(onchip.RSTCSR), F(onchip.SBYCR),
	F(onchip.CCR), F(onchip.ICR), F(onchip.IPRA), F(onchip.VCRWDT), F(onchip.DVSR), F(onchip.DVDNT), F(onchip.DVCR),
	F(onchip.VCRDIV), F(onchip.DVDNTH), F(onchip.DVDNTL), F(onchip.DVDNTUH), F(onchip.DVDNTUL), F(onchip.BARA),
	F(onchip.BAMRA), F(onchip.BBRA), F(onchip.BARB), F(onchip.BAMRB), F(onchip.BBRB), F(onchip.BDRB), F(onchip.BDMRB),
	F(onchip.BRCR), F(onchip.SAR0), F(onchip.DAR0), F(onchip.TCR0), F(onchip.CHCR0), F(onchip.SAR1), F(onchip.DAR1),
	F(onchip.TCR1), F(onchip.CHCR1), F(onchip.CHCR1M), F(onchip.VCRDMA0), F(onchip.VCRDMA1), F(onchip.DMAOR),
	F(onchip.BCR1), F(onchip.BCR2), F(onchip.WCR), F(onchip.MCR), F(onchip.RTCSR), F(onchip.RTCNT), F(onchip.RTCOR),
	F(onchip.CHCR0M)
};
#undef F
#define NF (sizeof(krplay_fields) / sizeof(krplay_fields[0]))
const unsigned krplay_nfields = NF, krplay_f_ira = 0;

uint32_t krplay_get(const SH2_struct *sh, unsigned f)
{
	const uint8_t *p = (const uint8_t *)sh + krplay_fields[f].off;
	uint16_t h;
	uint32_t w;
	switch (krplay_fields[f].size) {
	case 0: return (uint32_t)SH2GetBlockable(sh);
	case 1: return *p;
	case 2: memcpy(&h, p, 2); return h;
	default: memcpy(&w, p, 4); return w;
	}
}

void krplay_set(SH2_struct *sh, unsigned f, uint32_t v)
{
	uint8_t *p = (uint8_t *)sh + krplay_fields[f].off;
	const uint16_t h = (uint16_t)v;
	switch (krplay_fields[f].size) {
	case 0: SH2SetBlockable(sh, v != 0); break;
	case 1: *p = (uint8_t)v; break;
	case 2: memcpy(p, &h, 2); break;
	default: memcpy(p, &v, 4);
	}
}

static uint32_t mix(uint32_t h, uint32_t v)
{
	h = (h ^ v) * 0x9E3779B1u;
	return h ^ h >> 15;
}

/* the offsets differ between hosts: sizes and order only */
uint32_t krplay_layout(void)
{
	uint32_t h = NF;
	unsigned i;
	for (i = 0; i < NF; i++)
		h = mix(h, krplay_fields[i].size);
	return h;
}

uint32_t krplay_state_hash(const SH2_struct *sh)
{
	uint32_t h = 1;
	unsigned i;
	for (i = 0; i < NF; i++)
		h = mix(h, krplay_get(sh, i));
	return h;
}

uint32_t krplay_ram_hash(void)
{
	uint32_t h = 1, i;
	for (i = 0; i < 0x100000; i += 4)
		h = mix(mix(h, T2ReadLong(HighWram, i)), T2ReadLong(LowWram, i));
	return h;
}

uint32_t krplay_bios_hash(void)
{
	uint32_t h = 1, i;
	for (i = 0; i < 0x80000; i += 4)
		h = mix(h, T2ReadLong(BiosRom, i));
	return h;
}

//////////////////////////////////////////////////////////////////////////////
// the bus lists

#define PAGES 0x1000
typedef struct {
	readbytefunc rb[2][PAGES];
	readwordfunc rw[2][PAGES];
	readlongfunc rl[2][PAGES];
	writebytefunc wb[2][PAGES];
	writewordfunc ww[2][PAGES];
	writelongfunc wl[2][PAGES];
} lists;
static lists *orig;

uint32_t (*krplay_access)(int write, int size, uint32_t addr, uint32_t v);

static SH2_struct *cpu;	/* the CPU of the running slice */
static int depth;	/* in a device handler: what it does is outside */
static uint32_t rec_access(int write, int size, uint32_t addr, uint32_t v);
static void rec_access_end(uint32_t v);

/* recorder: the handler itself between the access's record and its effects; not logged: the SCU's DMA between slices, the
   accesses a handler makes */
#define REC_R(name, type, size, list, c) \
static type FASTCALL name(SH2_struct *sh, u8 *m, u32 a) \
{ \
	type v; \
	if (!cpu || depth) \
		return orig->list[c][(a >> 16) & 0xFFF](sh, m, a); \
	rec_access(0, size, a, 0); \
	v = orig->list[c][(a >> 16) & 0xFFF](sh, m, a); \
	rec_access_end(v); \
	return v; \
}
#define REC_W(name, type, size, list, c) \
static void FASTCALL name(SH2_struct *sh, u8 *m, u32 a, type v) \
{ \
	if (!cpu || depth) { \
		orig->list[c][(a >> 16) & 0xFFF](sh, m, a, v); \
		return; \
	} \
	rec_access(1, size, a, v); \
	orig->list[c][(a >> 16) & 0xFFF](sh, m, a, v); \
	rec_access_end(v); \
}
#define PLAY_R(name, type, size) static type FASTCALL name(SH2_struct *sh, u8 *m, u32 a) \
{ (void)sh; (void)m; return (type)krplay_access(0, size, a, 0); }
#define PLAY_W(name, type, size) static void FASTCALL name(SH2_struct *sh, u8 *m, u32 a, type v) \
{ (void)sh; (void)m; krplay_access(1, size, a, v); }
REC_R(rec_rb, u8, 0, rb, 0) REC_R(rec_rw, u16, 1, rw, 0) REC_R(rec_rl, u32, 2, rl, 0)
REC_R(rec_crb, u8, 0, rb, 1) REC_R(rec_crw, u16, 1, rw, 1) REC_R(rec_crl, u32, 2, rl, 1)
REC_W(rec_wb, u8, 0, wb, 0) REC_W(rec_ww, u16, 1, ww, 0) REC_W(rec_wl, u32, 2, wl, 0)
REC_W(rec_cwb, u8, 0, wb, 1) REC_W(rec_cww, u16, 1, ww, 1) REC_W(rec_cwl, u32, 2, wl, 1)
PLAY_R(play_rb, u8, 0) PLAY_R(play_rw, u16, 1) PLAY_R(play_rl, u32, 2)
PLAY_W(play_wb, u8, 0) PLAY_W(play_ww, u16, 1) PLAY_W(play_wl, u32, 2)

static const struct {
	readbytefunc rb[2];
	readwordfunc rw[2];
	readlongfunc rl[2];
	writebytefunc wb[2];
	writewordfunc ww[2];
	writelongfunc wl[2];
} set[2] = {
	{ { rec_rb, rec_crb }, { rec_rw, rec_crw }, { rec_rl, rec_crl }, { rec_wb, rec_cwb }, { rec_ww, rec_cww }, { rec_wl, rec_cwl } },
	{ { play_rb, play_rb }, { play_rw, play_rw }, { play_rl, play_rl }, { play_wb, play_wb }, { play_ww, play_ww }, { play_wl, play_wl } }
};
static int set_now, set_bios;

/* BIOS ROM, Low and High Work RAM stay: they are inside (krplay_nobios: an access to the ROM is an error) */
static int device_page(unsigned i)
{
	return (i >= 0x010 || set_bios) && !(i >= 0x020 && i < 0x030) && !(i >= 0x600 && i < 0x800);
}

int krplay_lists_set(int player)
{
	unsigned i;
	if (orig || !(orig = malloc(sizeof(*orig))))
		return -1;
	set_now = player;
	set_bios = krplay_nobios;
#define ONE(f, list, clist) orig->f[0][i] = list[i]; orig->f[1][i] = clist[i]; \
	if (device_page(i)) { list[i] = set[player].f[0]; clist[i] = set[player].f[1]; }
	for (i = 0; i < PAGES; i++) {
		ONE(rb, ReadByteList, CacheReadByteList)
		ONE(rw, ReadWordList, CacheReadWordList)
		ONE(rl, ReadLongList, CacheReadLongList)
		ONE(wb, WriteByteList, CacheWriteByteList)
		ONE(ww, WriteWordList, CacheWriteWordList)
		ONE(wl, WriteLongList, CacheWriteLongList)
	}
#undef ONE
	return 0;
}

unsigned krplay_lists_restore(void)
{
	unsigned i, n = 0;
	if (!orig)
		return 0;
#define ONE(f, list, clist) if (list[i] == set[set_now].f[0] && clist[i] == set[set_now].f[1]) \
	{ list[i] = orig->f[0][i]; clist[i] = orig->f[1][i]; } else same = 0;
	for (i = 0; i < PAGES; i++) {
		int same = 1;
		if (!device_page(i))
			continue;
		ONE(rb, ReadByteList, CacheReadByteList)
		ONE(rw, ReadWordList, CacheReadWordList)
		ONE(rl, ReadLongList, CacheReadLongList)
		ONE(wb, WriteByteList, CacheWriteByteList)
		ONE(ww, WriteWordList, CacheWriteWordList)
		ONE(wl, WriteLongList, CacheWriteLongList)
		n += !same;
	}
#undef ONE
	free(orig);
	orig = NULL;
	return n;
}

/* the VDP1 puts its frame buffer's handlers in again when the pixel size changes (TVMR; vdp1.c): ours in front of them */
static void fb_pages(void)
{
	unsigned i;
#define ONE(f, list, clist) if (list[i] != set[0].f[0]) { orig->f[0][i] = list[i]; list[i] = set[0].f[0]; } \
	if (clist[i] != set[0].f[1]) { orig->f[1][i] = clist[i]; clist[i] = set[0].f[1]; }
	if (!orig || set_now != 0 || ReadWordList[0x5C8] == set[0].rw[0])
		return;
	for (i = 0x5C8; i <= 0x5CB; i++) {
		ONE(rb, ReadByteList, CacheReadByteList)
		ONE(rw, ReadWordList, CacheReadWordList)
		ONE(rl, ReadLongList, CacheReadLongList)
		ONE(wb, WriteByteList, CacheWriteByteList)
		ONE(ww, WriteWordList, CacheWriteWordList)
		ONE(wl, WriteLongList, CacheWriteLongList)
	}
#undef ONE
}

//////////////////////////////////////////////////////////////////////////////
// the output

static FILE *f;
static uint8_t *mem;
static uint32_t mem_size;
static uint8_t *buf;		/* the records of the running slice: its budget may still change */
static size_t n_buf, cap;
static int failed;
static uint64_t n_bytes, n_slice, n_acc[2], n_int, n_ram, n_state, n_cut;

static uint8_t *room(size_t n)
{
	uint8_t *p;
	if (n_buf + n > cap) {
		const size_t c = (n_buf + n) * 2 + 0x10000;
		if (!(p = realloc(buf, c))) {
			failed = 1;
			n_buf = 0;	/* the log is lost; what is there is large enough for any record but Work RAM's */
			if (n > cap)
				return NULL;
		} else {
			buf = p;
			cap = c;
		}
	}
	p = buf + n_buf;
	n_buf += n;
	return p;
}

static void at32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void out8(uint32_t v)
{
	uint8_t *p = room(1);
	if (p)
		*p = (uint8_t)v;
}

static void out32(uint32_t v)
{
	uint8_t *p = room(4);
	if (p)
		at32(p, v);
}

static void drain(void)
{
	if (mem) {
		if (krplay_used + n_buf > mem_size)
			failed = 1;
		else {
			memcpy(mem + krplay_used, buf, n_buf);
			krplay_used += (uint32_t)n_buf;
		}
	} else if (n_buf && fwrite(buf, 1, n_buf, f) != n_buf)
		failed = 1;
	n_bytes += n_buf;
	n_buf = 0;
}

//////////////////////////////////////////////////////////////////////////////
// the recorder

static int started, held, stopping, finished, bad_bios;
static unsigned pages;
static size_t slice_at, target_at, value_at;	/* in buf: the running slice's budget, the last target_cycles an access set in it (0:
						   none), the running access's value */
static int value_size;
static uint32_t c0;
static uint32_t snap[2][NF], rows[2];
static struct { uint32_t at, end; uint8_t low; } dirty[64];
static unsigned n_dirty;

static SH2_struct *ctx(int c) { return c ? SSH2 : MSH2; }

static void take(void)
{
	unsigned c, i;
	for (c = 0; c < 2; c++)
		for (i = 0; i < NF; i++)
			snap[c][i] = krplay_get(ctx((int)c), i);
	rows[0] = lastHWRamBankCol;
	rows[1] = lastLWRamBankCol;
}

/* the Work RAM written and the fields changed since take() (or the last call) */
static void effects(void)
{
	unsigned c, i;
	fb_pages();
	for (i = 0; i < n_dirty; i++) {
		u8 *m = dirty[i].low ? LowWram : HighWram;
		const uint32_t n = dirty[i].end - dirty[i].at;
		uint32_t k;
		uint8_t *p;
		out8(KRPLAY_MEM | (uint32_t)dirty[i].low << 4);
		out32(dirty[i].at);
		out32(n);
		if ((p = room(n)))
			for (k = 0; k < n; k++)
				p[k] = T2ReadByte(m, dirty[i].at + k);
		n_ram += n;
	}
	n_dirty = 0;
	for (c = 0; c < 2; c++) {
		size_t count_at = 0;
		unsigned n = 0;
		for (i = 0; i < NF; i++) {
			const uint32_t v = krplay_get(ctx((int)c), i);
			if (v == snap[c][i])
				continue;
			snap[c][i] = v;
			if (!n++) {
				out8(KRPLAY_STATE | c << 4);
				count_at = n_buf;
				out8(0);
			}
			out8(i);
			if (cpu == ctx((int)c) && krplay_fields[i].off == offsetof(SH2_struct, target_cycles))
				target_at = n_buf;
			out32(v);
		}
		if (n && count_at < n_buf)
			buf[count_at] = (uint8_t)n;
		n_state += n;
	}
	if (rows[0] != lastHWRamBankCol || rows[1] != lastLWRamBankCol) {
		rows[0] = lastHWRamBankCol;
		rows[1] = lastLWRamBankCol;
		out8(KRPLAY_ROWS);
		out32(rows[0]);
		out32(rows[1]);
	}
}

static uint32_t rec_access(int write, int size, uint32_t addr, uint32_t v)
{
	depth = 1;
	take();
	out8((write ? KRPLAY_WRITE : KRPLAY_READ) | (uint32_t)(cpu->isslave ? 1 : 0) << 4 | (uint32_t)size << 5);
	out32(addr);
	out32(cpu->cycles);
	value_at = n_buf;
	value_size = 1 << size;
	room((size_t)value_size);
	n_acc[write]++;
	if ((addr >> 16 & 0xFFF) < 0x010)
		bad_bios = 1;	/* only with krplay_nobios */
	if (write && !failed) {
		int i;
		for (i = 0; i < value_size; i++)
			buf[value_at + (size_t)i] = (uint8_t)(v >> 8 * (value_size - 1 - i));
	}
	return v;
}

static void rec_access_end(uint32_t v)
{
	int i;
	for (i = 0; i < value_size && !failed; i++)
		buf[value_at + (size_t)i] = (uint8_t)(v >> 8 * (value_size - 1 - i));
	effects();
	depth = 0;
}

static void out_ram(u8 *m)
{
	uint32_t i = 0;
	while (i < 0x100000) {
		uint32_t z = i, e, k;
		uint8_t *p;
		while (z < 0x100000 && !T2ReadLong(m, z))
			z += 4;
		/* the bytes up to the next 16 zeros */
		for (e = z; e < 0x100000; e += 4)
			if (e + 16 <= 0x100000 && !(T2ReadLong(m, e) | T2ReadLong(m, e + 4) | T2ReadLong(m, e + 8) | T2ReadLong(m, e + 12)))
				break;
		out32(z - i);
		out32(e - z);
		if ((p = room(e - z)))
			for (k = z; k < e; k++)
				*p++ = T2ReadByte(m, k);
		i = e;
	}
}

static void out_start(void)
{
	unsigned c, i;
	out32(KRPLAY_MAGIC);
	out32(KRPLAY_VERSION);
	out32(krplay_layout());
	out32(krplay_nobios ? 0 : krplay_bios_hash());
	for (c = 0; c < 2; c++) {
		const SH2_struct *sh = ctx((int)c);
		for (i = 0; i < NF; i++)
			out32(krplay_get(sh, i));
		for (i = 0; i < 0x100; i++)
			out32(sh->AddressArray[i]);
		for (i = 0; i < 0x1000; i++)
			out8(sh->DataArray[i]);
	}
	out32(lastHWRamBankCol);
	out32(lastLWRamBankCol);
	out_ram(HighWram);
	out_ram(LowWram);
}

static void finish(void)
{
	effects();
	out8(KRPLAY_HASH);
	out32(krplay_ram_hash());
	out8(KRPLAY_EOF);
	drain();
	pages = krplay_lists_restore();
	finished = 1;
	krplay_on = 0;
}

void krplay_hold(void) { held = 1; }
void krplay_go(void) { held = 0; }
void krplay_stop(void) { stopping = 1; }
int krplay_prog(const char *path) { return krprog_load(path); }	/* a weak reference to krprog.c alone would not link it in */

void krplay_begin(SH2_struct *sh, uint32_t cycles)
{
	if (cpu)
		return;
	if (krplay_first) {
		void (*const fn)(void) = krplay_first;
		krplay_first = NULL;
		fn();
	}
	if (held)
		return;
	if (!started) {
		if (krplay_lists_set(0) != 0) {
			failed = 1;
			krplay_on = 0;
			return;
		}
		if (krplay_nobios) {	/* the first fetch of a word costs the row change (memory.c), as each does in a replay, which starts
					   with nothing decoded: forget what the program's first part left */
			SH2WriteNotify(MSH2, 0x06000000u, 0x100000);
			SH2WriteNotify(MSH2, 0x00200000u, 0x100000);
		}
		started = 1;
		n_dirty = 0;
		out_start();
	} else
		effects();
	cpu = sh;
	c0 = sh->cycles;
	target_at = 0;
	out8(KRPLAY_SLICE | (uint32_t)(sh->isslave ? 1 : 0) << 4);
	slice_at = n_buf;
	out32(cycles);
}

void krplay_end(SH2_struct *sh)
{
	if (cpu != sh)
		return;
	out8(KRPLAY_STOP | (uint32_t)(sh->isslave ? 1 : 0) << 4);
	out32(sh->cycles);
	out32(sh->regs.PC);
	out32(krplay_state_hash(sh));
	if (krplay_nobios && (sh->regs.PC >> 16 & 0xFFF) < 0x010)
		bad_bios = 1;
	cpu = NULL;
	take();
	if (++n_slice % krplay_hash_every == 0) {
		out8(KRPLAY_HASH);
		out32(krplay_ram_hash());
	}
	drain();
	if (stopping)
		finish();
}

/* Work RAM [start, start + length) is being written from outside: its bytes are read with the effects */
void krplay_ram(uint32_t start, uint32_t length)
{
	const uint32_t a = start & 0x1FFFFFFF;
	const int low = a >= 0x00200000 && a < 0x00300000;
	uint32_t at = a & 0xFFFFF, end;
	unsigned i;

	if (!started || (cpu && !depth) || !length || (!low && (a < 0x06000000 || a >= 0x08000000)))
		return;
	if (length >= 0x100000) {
		at = 0;
		length = 0x100000;
	}
	end = at + length;
	if (end > 0x100000) {
		krplay_ram((low ? 0x00200000u : 0x06000000u), end - 0x100000);
		end = 0x100000;
	}
	for (i = n_dirty; i-- > 0;)
		if (dirty[i].low == low && at <= dirty[i].end && end >= dirty[i].at)
			break;
	if (i == (unsigned)-1) {
		if (n_dirty < sizeof(dirty) / sizeof(dirty[0])) {
			dirty[n_dirty].low = (uint8_t)low;
			dirty[n_dirty].at = at;
			dirty[n_dirty++].end = end;
			return;
		}
		for (i = 0; i < n_dirty - 1 && dirty[i].low != low; i++)	/* full: one range over both */
			;
		if (dirty[i].low != low) {	/* (every range is of the other RAM: that one first) */
			effects();
			krplay_ram(start, length);
			return;
		}
	}
	if (at < dirty[i].at)
		dirty[i].at = at;
	if (end > dirty[i].end)
		dirty[i].end = end;
}

/* the core is about to be told of an interrupt raised from outside: in its place among the effects, because the hook the
   core sets and a write over the same word depend on their order */
void krplay_irq(SH2_struct *sh)
{
	if (!started || (cpu && !depth))
		return;
	effects();
	out8(KRPLAY_INT | (uint32_t)(sh->isslave ? 1 : 0) << 4);
	n_int++;
}

/* it was told: what that changed (the fetch at PC: bus flag, blocked flag, open row, cycles; PC after a sleep) the core of the
   player does itself; what the outside then puts back to its value from before is a change */
void krplay_told(SH2_struct *sh)
{
	(void)sh;
	if (started && (!cpu || depth))
		take();
}

/* target_cycles was lowered after a store: a slice with this budget from its start ends at the same instruction (at
   least a cycle past the store: the instructions before it ended at its cycle count or earlier). An access that set the
   target before it in the slice: that value is the one to lower */
void krplay_cut(SH2_struct *sh)
{
	uint32_t b;
	if (cpu != sh || depth)
		return;
	b = sh->target_cycles - c0;
	if ((int32_t)(sh->cycles + 1 - c0 - b) > 0)
		b = sh->cycles + 1 - c0;
	if (!failed)
		at32(buf + (target_at ? target_at : slice_at), target_at ? c0 + b : b);
	n_cut++;
}

static void start(void)
{
	started = failed = depth = held = stopping = finished = bad_bios = 0;
	pages = 0;
	cpu = NULL;
	n_buf = 0;
	n_dirty = 0;
	krplay_used = 0;
	n_bytes = n_slice = n_acc[0] = n_acc[1] = n_int = n_ram = n_state = n_cut = 0;
	krplay_on = 1;
}

int krplay_open(const char *path)
{
	mem = NULL;
	if (!(f = fopen(path, "wb")))
		return -1;
	start();
	return 0;
}

void krplay_mem(void *to, uint32_t size)
{
	f = NULL;
	mem = to;
	mem_size = size;
	start();
}

int krplay_report(const char *label, void (*line)(const char *))
{
	int bad;
	char s[320];

	if (!f && !mem)
		return 0;
	krplay_on = 0;
	krplay_first = NULL;
	if (started && !finished)
		finish();
	if (f && fclose(f) != 0)
		failed = 1;
	bad = !started || failed || pages || bad_bios || (krplay_nobios && !stopping);	/* an own program says when it is done */
	if (failed)
		krplay_used = 0;
	snprintf(s, sizeof(s), "KRPLAY %s result=%s bytes=%llu slices=%llu reads=%llu writes=%llu ints=%llu ram_bytes=%llu "
		 "state_fields=%llu cuts=%llu pages_replaced=%u stop=%s bios=%s", label, bad ? "BAD" : "written",
		 (unsigned long long)n_bytes, (unsigned long long)n_slice, (unsigned long long)n_acc[0],
		 (unsigned long long)n_acc[1], (unsigned long long)n_int, (unsigned long long)n_ram,
		 (unsigned long long)n_state, (unsigned long long)n_cut, pages,
		 stopping ? "program" : "end", bad_bios ? "READ" : krplay_nobios ? "none" : "yes");
	if (line)
		line(s);
	free(buf);
	buf = NULL;
	cap = n_buf = 0;
	f = NULL;
	mem = NULL;
	started = 0;
	return bad;
}
