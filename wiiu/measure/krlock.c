/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H6: lockstep of the recompiler against the interpreter's handlers, see krlock.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krlock.h"
#include "sh2core.h"
#include "memory.h"

int krlock_on;
uint32_t krlock_used;
int krlock_diff;
char krlock_text[200];

static FILE *f;
static char fbuf[1 << 20];
static uint8_t *mem;
static uint32_t mem_size;
static int no_links, have, eof;
static uint32_t slice;
static uint64_t n_rec, n_pts, n_mem, n_mem_bad;
static krlock_rec rec;		/* reader: the next record */
static krlock_rec prev[2];	/* reader: per CPU the state at the last record that matched, the last point */
static krlock_rec last[2];

static void to_stdout(const char *s) { puts(s); fflush(stdout); }
void (*krlock_out)(const char *) = to_stdout;

static uint32_t fnv(uint32_t h, const void *p, uint32_t n)
{
	const uint8_t *b = p;
	while (n--)
		h = (h ^ *b++) * 16777619u;
	return h;
}

static uint32_t hash_ram(const uint8_t *p)
{
	uint64_t h = 0xcbf29ce484222325ull, v;
	uint32_t i;
	for (i = 0; i < 0x100000; i += 8) {
		memcpy(&v, p + i, 8);
		h = (h ^ v) * 0x9E3779B97F4A7C15ull;
		h ^= h >> 29;
	}
	return (uint32_t)(h ^ h >> 32);
}

static void take(krlock_rec *o, SH2_struct *sh, int where)
{
	memset(o, 0, sizeof(*o));
	o->slice = slice;
	o->where = (uint32_t)where;
	o->cpu = sh->isslave ? 1 : 0;
	memcpy(o->r, sh->regs.R, sizeof(o->r));
	o->sr = sh->regs.SR.all;
	o->gbr = sh->regs.GBR;
	o->vbr = sh->regs.VBR;
	o->mach = sh->regs.MACH;
	o->macl = sh->regs.MACL;
	o->pr = sh->regs.PR;
	o->pc = sh->regs.PC;
	o->cycles = sh->cycles;
	o->target = sh->target_cycles;
	o->flags = sh->isAccessingCPUBUS | (uint32_t)sh->isSleeping << 8 | (uint32_t)sh->intPriority << 16 |
		   (uint32_t)sh->intVector << 24;
	o->ira = sh->interruptReturnAddress;
	o->depth = (uint32_t)(int32_t)sh->branchDepth;
}

/* the parts that cost time: only for records and the states compared with one */
static void take_rest(krlock_rec *o, SH2_struct *sh)
{
	/* the FRT as of now: FRTExec is lazy (every FRT register access runs it first and its step composes), and the
	   poll loops' closed form (F4L) skips FTCSR reads that would only have brought it up to date; so FRC and
	   leftover are hashed as one step from frtcycles to cycles leaves them (frtcycles itself is not) */
	Onchip_struct oc;
	uint32_t h, t = sh->cycles - sh->frtcycles + sh->frc.leftover, lo;
	memcpy(&oc, &sh->onchip, sizeof(oc));
	oc.FRC.all = (u16)(oc.FRC.all + (t >> sh->frc.shift));
	lo = t & ((1u << sh->frc.shift) - 1);
	h = fnv(2166136261u, &oc, sizeof(oc));
	h = fnv(h, &lo, sizeof(lo));
	h = fnv(h, &sh->frc.shift, sizeof(sh->frc.shift));
	h = fnv(h, &sh->wdt, sizeof(sh->wdt));
	o->onchip = h;
	if (o->where == KRLOCK_END && slice % KRLOCK_MEM_EVERY == 0)
		o->mem = (hash_ram(HighWram) * 31 + hash_ram(LowWram)) | 1;
}

static int next_rec(void)
{
	if (mem) {
		if (n_rec * sizeof(rec) + sizeof(rec) > mem_size)
			return 0;
		memcpy(&rec, mem + n_rec * sizeof(rec), sizeof(rec));
	} else if (fread(&rec, sizeof(rec), 1, f) != 1)
		return 0;
	n_rec++;
	return 1;
}

static void put_rec(const krlock_rec *o)
{
	if (mem) {
		if (krlock_used + sizeof(*o) <= mem_size) {
			memcpy(mem + krlock_used, o, sizeof(*o));
			krlock_used += sizeof(*o);
		} else
			krlock_on = 0;	/* full: the reader ends at the last record */
	} else
		fwrite(o, sizeof(*o), 1, f);
	n_rec++;
}

//////////////////////////////////////////////////////////////////////////////
// the difference

static const char *const names[] = { "slice", "where", "cpu", "R0", "R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8", "R9",
	"R10", "R11", "R12", "R13", "R14", "R15", "SR", "GBR", "VBR", "MACH", "MACL", "PR", "PC", "cycles", "target",
	"flags", "ira", "depth", "onchip", "mem" };
#define FIELDS (sizeof(krlock_rec) / 4)

static void outf(const char *fmt, const char *a, uint32_t b, uint32_t c, uint32_t d, const char *e)
{
	char s[200];
	snprintf(s, sizeof(s), fmt, a, (unsigned)b, (unsigned)c, (unsigned)d, e);
	krlock_out(s);
}

static uint16_t word_at(uint32_t a)
{
	switch ((a >> 20) & 0x1FF) {
	case 0x000: return T2ReadWord(BiosRom, a & 0x7FFFF);
	case 0x002: return T2ReadWord(LowWram, a & 0xFFFFF);
	default: return ((a >> 20) & 0x1F0) == 0x060 ? T2ReadWord(HighWram, a & 0xFFFFF) : 0xFFFF;
	}
}

static void words(const char *tag, uint32_t pc)
{
	char s[200];
	int i, n = snprintf(s, sizeof(s), "KRLOCK %s %08x:", tag, (unsigned)pc);
	for (i = 0; i < 33; i++)
		n += snprintf(s + n, sizeof(s) - n, " %04x", word_at(pc + 2 * (uint32_t)i));
	krlock_out(s);
}

/* kind 0: the state differs at the same place; 1: the handlers passed the record's cycle count elsewhere */
static void differ(const krlock_rec *now, int kind)
{
	const krlock_rec *p = &prev[rec.cpu];
	const uint32_t *a = (const uint32_t *)&rec, *b = (const uint32_t *)now, *c = (const uint32_t *)p;
	unsigned i;

	krlock_diff = 1;
	snprintf(krlock_text, sizeof(krlock_text), "block=%08x %s cpu=%u slice=%u record=%llu", (unsigned)p->pc,
		 kind ? "jit_state_not_on_the_interpreter's_path" : "state_differs", (unsigned)rec.cpu, (unsigned)rec.slice,
		 (unsigned long long)n_rec);
	krlock_out("KRLOCK ---- first difference ----");
	krlock_out(krlock_text);
	words("the block ran from", p->pc);
	outf("KRLOCK %-7s %08x %08x %08x%s", "field", 0, 0, 0, "   (at the block's entry, generated code after, handlers after)");
	for (i = 1; i < FIELDS; i++)
		outf("KRLOCK %-7s %08x %08x %08x%s", names[i], c[i], a[i], b[i], i > 1 && a[i] != b[i] ? "  <-- differs" : "");
	if (kind) {
		const krlock_rec *l = &last[rec.cpu];
		outf("KRLOCK %s: the handlers' state before: pc %08x cycles %08x slice %u%s", "path", l->pc, l->cycles, l->slice, "");
	}
}

static int equal(const krlock_rec *a, const krlock_rec *b)
{
	const uint32_t *x = (const uint32_t *)a, *y = (const uint32_t *)b;
	unsigned i;
	for (i = 2; i < FIELDS; i++)
		if (x[i] != y[i])
			return 0;
	return 1;
}

//////////////////////////////////////////////////////////////////////////////

static void reader(SH2_struct *sh, int where)
{
	krlock_rec now;
	int full = 0;

	if (krlock_diff || eof)
		return;
	take(&now, sh, where);
	n_pts++;
	for (;;) {
		int32_t d;
		if (!have && !(have = next_rec())) {
			eof = 1;
			return;
		}
		if ((int32_t)(now.slice - rec.slice) < 0)
			break;
		d = now.slice != rec.slice || now.cpu != rec.cpu ? 1 : (int32_t)(now.cycles - rec.cycles);
		if (d < 0)
			break;
		if (d > 0 && rec.where == KRLOCK_END && where != KRLOCK_END && now.slice == rec.slice && now.cpu == rec.cpu)
			break;	/* "bra ." entered past the target (doNotInterrupt) sets cycles back to it: compared at the end */
		if (d == 0 && (now.pc != rec.pc || (rec.where == KRLOCK_END) != (where == KRLOCK_END))) {
			if (where != KRLOCK_END)
				break;	/* the place may still come at this cycle count */
			d = 1;
		}
		if (!full) {
			take_rest(&now, sh);
			full = 1;
		}
		if (d > 0 || !equal(&rec, &now)) {
			differ(&now, d > 0);
			if (!mem) {
				krlock_out("KRLOCK result=DIFF");
				exit(3);
			}
			return;
		}
		if (rec.mem)
			n_mem++;
		prev[now.cpu] = now;
		have = 0;
	}
	last[now.cpu] = now;
}

int krlock_point(SH2_struct *sh, int where)
{
	if (krlock_on == 1) {
		if (where != KRLOCK_INSN) {
			krlock_rec o;
			take(&o, sh, where);
			take_rest(&o, sh);
			if (o.mem)
				n_mem++;
			put_rec(&o);
		}
	} else
		reader(sh, where);
	if (where == KRLOCK_END)
		slice++;
	return no_links;
}

static void start(int write, int links)
{
	no_links = write && !links;
	have = eof = krlock_diff = 0;
	slice = 0;
	n_rec = n_pts = n_mem = n_mem_bad = 0;
	krlock_used = 0;
	krlock_text[0] = 0;
	memset(prev, 0, sizeof(prev));
	memset(last, 0, sizeof(last));
	krlock_on = write ? 1 : 2;
}

int krlock_open(const char *path, int write, int links)
{
	mem = NULL;
	if (!(f = fopen(path, write ? "wb" : "rb")))
		return -1;
	setvbuf(f, fbuf, _IOFBF, sizeof(fbuf));
	start(write, links);
	return 0;
}

void krlock_mem(void *buf, uint32_t size, int write, int links)
{
	f = NULL;
	mem = buf;
	mem_size = size;
	start(write, links);
}

int krlock_report(const char *label, void (*line)(const char *))
{
	char s[200];
	int bad = 0;
	if (krlock_on == 0 && !mem)
		return 0;
	if (krlock_on != 1) {
		if (!krlock_diff && !eof && (have || next_rec()))
			bad = 1;	/* the generated code's run went on */
		bad |= krlock_diff || !n_rec;
	}
	snprintf(s, sizeof(s), "KRLOCK %s %s result=%s records=%llu points=%llu slices=%u mem_hashes=%llu", label,
		 krlock_on == 1 ? "writer" : "reader", krlock_on == 1 ? "written" : bad ? "DIFF" : "equal",
		 (unsigned long long)n_rec, (unsigned long long)n_pts, (unsigned)slice, (unsigned long long)n_mem);
	if (line)
		line(s);
	if (f)
		fclose(f);
	f = NULL;
	mem = NULL;
	krlock_on = 0;
	return bad;
}
