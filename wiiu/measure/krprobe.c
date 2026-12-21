/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Event counters (bench probe=1), see krprobe.h. Counting only: nothing here writes emulator
 * state. Times are cycles of a global clock that the cycle loop advances slice by slice (krp_slice); inside a
 * slice the running CPU's time is that clock plus the cycles it ran in the slice. */
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include "krprobe.h"
#ifdef KRONOS_SCHED
#include "krsched.h"   /* KR_CUT_* */
#endif
#include "krledger.h"
#include "sh2core.h"
#include "yabause.h"

int krp_on;

/* ---- clock ---- */
static uint64_t gclk;          /* cycles at the start of the current slice */
static uint32_t slice_n;       /* its length */
static uint32_t cpu_c0[2];     /* each CPU's cycle counter at the slice start */
static uint64_t slices, frames_seen;

void krp_slice(uint32_t n)
{
	gclk += slice_n;
	slice_n = n;
	cpu_c0[0] = MSH2->cycles;
	cpu_c0[1] = SSH2->cycles;
	slices++;
}

static uint64_t now_cpu(const SH2_struct *sh)
{
	return gclk + (uint32_t)(sh->cycles - cpu_c0[sh->isslave ? 1 : 0]);
}

static uint64_t now_any(void)
{
	const SH2_struct *sh = (const SH2_struct *)krl_cur_sh2;
	return sh ? now_cpu(sh) : gclk + slice_n;
}

/* cycle buckets: <=32 <=64 <=128 <=256 <=512 <=1024 <=4096 more */
#define NB 8
static int bucket(uint64_t d)
{
	static const uint32_t edge[NB - 1] = { 32, 64, 128, 256, 512, 1024, 4096 };
	int i;
	for (i = 0; i < NB - 1; i++)
		if (d <= edge[i])
			return i;
	return NB - 1;
}

/* ---- interrupts ---- */
static uint64_t raise_n[2][KRP_IS_N], notify_n[2], ic_n[2][2], scu_n[32];
static uint64_t req_t[2][128];         /* earliest request not yet taken (+1), per CPU and vector */
static uint64_t raise_t[2];            /* time intPriority was set (+1) */
typedef struct { uint64_t n, nreq, sreq, mreq, sraise, mraise, b[NB]; } intstat;
static intstat ist[2][128];

static void req(int cpu, int vec, uint64_t t)
{
	/* the latest event of that source: a request the CPU leaves masked for long is taken for the next event */
	req_t[cpu][vec & 0x7F] = t + 1;
}

void krp_int_raise(const void *p, int src)
{
	const SH2_struct *sh = (const SH2_struct *)p;
	const int c = sh->isslave ? 1 : 0;
	const uint64_t t = now_any();
	raise_n[c][src]++;
	raise_t[c] = t + 1;
	req(c, sh->intVector, t);
}

void krp_int_take(const void *p);
/* busy-wait episodes are told about interrupts (below) */
static void ep_irq(int c, uint64_t t);

void krp_int_take(const void *p)
{
	const SH2_struct *sh = (const SH2_struct *)p;
	const int c = sh->isslave ? 1 : 0, v = sh->intVector & 0x7F;
	const uint64_t t = now_cpu(sh);
	intstat *s = &ist[c][v];
	s->n++;
	if (req_t[c][v]) {
		/* raised by the other CPU later in the same slice than this CPU's own clock: 0 */
		const uint64_t d = t + 1 >= req_t[c][v] ? t + 1 - req_t[c][v] : 0;
		s->nreq++;
		s->sreq += d;
		if (d > s->mreq)
			s->mreq = d;
		s->b[bucket(d)]++;
		req_t[c][v] = 0;
	}
	if (raise_t[c]) {
		const uint64_t d = t + 1 >= raise_t[c] ? t + 1 - raise_t[c] : 0;
		s->sraise += d;
		if (d > s->mraise)
			s->mraise = d;
		raise_t[c] = 0;
	}
	ep_irq(c, t);
}

void krp_int_notify(const void *p)
{
	notify_n[((const SH2_struct *)p)->isslave ? 1 : 0]++;
}

static int ep_ic[2];   /* an input capture hit this CPU during its busy-wait episode */
void krp_ic(const void *w, const void *tg)
{
	const SH2_struct *ws = (const SH2_struct *)w, *ts = (const SH2_struct *)tg;
	const int a = ws && ws->isslave ? 1 : 0, b = ts->isslave ? 1 : 0;
	ic_n[a][b]++;
	req(b, (ts->onchip.VCRC >> 8) & 0x7F, now_any());
	ep_ic[b] = 1;
}

void krp_scu_int(int id, int mvec)
{
	const uint64_t t = now_any();
	scu_n[id & 31]++;
	req(0, mvec, t);
	if (yabsys.IsSSH2Running) {
		if (id == 0)
			req(1, 0x43, t);   /* V-blank-IN, the slave's auto vector (scu.c ScuTestInterruptMask) */
		else if (id == 2)
			req(1, 0x41, t);   /* H-blank-IN */
	}
}

/* ---- memory regions ---- */
enum { RG_BIOS, RG_SMPC, RG_BUP, RG_LWRAM, RG_MINIT, RG_CART, RG_CS2, RG_SCSPRAM, RG_SCSPREG, RG_V1RAM, RG_V1FB,
       RG_V1REG, RG_V2RAM, RG_V2CRAM, RG_V2REG, RG_SCUREG, RG_HWRAM, RG_ONCHIP, RG_CACHE, RG_OTHER, RG_N };
static const char *const rg_name[RG_N] = { "bios", "smpc", "bup", "lwram", "minit", "cart", "cs2", "scspram",
	"scspreg", "v1ram", "v1fb", "v1reg", "v2ram", "v2cram", "v2reg", "scureg", "hwram", "onchip", "cache", "other" };

static int region(uint32_t addr)
{
	const uint32_t top = addr >> 29;
	uint32_t a;
	if (top == 7)
		return addr >= 0xFFFFFE00 ? RG_ONCHIP : RG_OTHER;
	if (top == 2 || top == 3 || top == 6)
		return RG_CACHE;   /* purge / address array / data array */
	a = addr & 0x1FFFFFFF;
	if (a < 0x00100000)
		return RG_BIOS;
	if (a < 0x00180000)
		return RG_SMPC;
	if (a < 0x00200000)
		return RG_BUP;
	if (a < 0x00300000)
		return RG_LWRAM;
	if (a >= 0x01000000 && a < 0x02000000)
		return RG_MINIT;
	if (a >= 0x02000000 && a < 0x05800000)
		return RG_CART;
	if (a >= 0x05800000 && a < 0x05900000)
		return RG_CS2;
	if (a >= 0x05A00000 && a < 0x05B00000)
		return RG_SCSPRAM;
	if (a >= 0x05B00000 && a < 0x05C00000)
		return RG_SCSPREG;
	if (a >= 0x05C00000 && a < 0x05C80000)
		return RG_V1RAM;
	if (a >= 0x05C80000 && a < 0x05D00000)
		return RG_V1FB;
	if (a >= 0x05D00000 && a < 0x05E00000)
		return RG_V1REG;
	if (a >= 0x05E00000 && a < 0x05F00000)
		return RG_V2RAM;
	if (a >= 0x05F00000 && a < 0x05F80000)
		return RG_V2CRAM;
	if (a >= 0x05F80000 && a < 0x05FE0000)
		return RG_V2REG;
	if (a >= 0x05FE0000 && a < 0x06000000)
		return RG_SCUREG;
	if (a >= 0x06000000 && a < 0x08000000)
		return RG_HWRAM;
	return RG_OTHER;
}

static uint64_t acc[3][RG_N][2];       /* source (master, slave, DMA/none) x region x read/write */
static uint64_t v1rd[3][3][2];         /* VDP1 reads per source: regs / EDSR / framebuffer, x vblank(0) / visible(1) */
static uint64_t jit_inline[2][2];      /* generated code's own Work RAM accesses: High / Low x read / write */

/* cross-CPU pages: Work RAM in 256-byte pages (High 0-4095, Low 4096-8191) */
typedef struct {
	uint64_t wt;      /* last write (+1) */
	uint64_t rt[2];   /* last read per CPU (+1) */
	uint8_t w;        /* last writer: 1 master, 2 slave, 3 DMA */
	uint8_t seen;     /* CPUs that read since that write */
	uint8_t rpend;    /* CPUs whose read no write by another source has followed yet */
} page;
static page *pg;
static uint64_t xr[3][2][NB], xr_neg[3][2];   /* first read by CPU c of a page last written by w (0 m, 1 s, 2 DMA) */
static uint64_t xw[2][NB], xw_neg[2];          /* a write by CPU c into a page the other CPU read since */

/* ---- busy-wait episodes (kronos_sh2core=10: every block goes through the dispatcher) ---- */
typedef struct {
	int on, in_irq, nw, lw, closed_by;
	uint32_t pc, n;
	uint64_t t0, irq_t, irq_cyc, iters, irqs, lw_t, body;   /* body: cycles run in the loop's own code */
	uint32_t cpc;   /* pc without mirror bits, for the code-fetch filter */
	uint32_t wa[4];
	uint8_t wsz[4];
	void *loop;   /* its loop record */
} episode;
static episode ep[2];

enum { WK_NONE, WK_OWN_IRQ, WK_OWN, WK_OTHER, WK_DMA, WK_FRT_IC, WK_HWREG, WK_IRQ_OTHER, WK_IRQ_NORET, WK_N };
static const char *const wk_name[WK_N] = { "none", "own_irq", "own", "other_cpu", "dma", "frt_ic", "hw_reg",
	"irq_other", "irq_noret" };

/* ---- span scheduler: watch sets and out-of-order exchanges ----
   Watch sets per reading CPU, in Work RAM pages (High 0-4095, Low 4096-8191): wpoll = pages a single-block busy-wait
   loop of that CPU polls (what a runtime poll classifier marks: the loop's Work RAM loads); wlearn = pages that
   already carried an exchange to that CPU (a seed list learned online = a per-game seed from an earlier run).
   Exchanges (first read by c of a page the other CPU wrote) and all writes by c into pages the other CPU watches
   (= cuts / hot-window triggers) are counted per set. Word-granular (4 bytes) global times: a read that saw a value
   written at a later global time (early: the writer ran ahead) and a write at an earlier global time than a read
   of the same word the other CPU already made (stale: the reader ran ahead and saw the old value). */
static uint8_t wpoll[2][8192], wlearn[2][8192];
static uint32_t xpage[2][8192];   /* exchanges per page and reader */
static uint64_t xa_n[2][2], xa_poll[2][2], xa_learn[2][2], xa_any[2][2];   /* [reader][all, gap <= 64] */
static uint64_t wa_n[2], wa_poll[2], wa_learn[2], wa_any[2];               /* writes by c into the other's sets */
static uint64_t early_n[2], early_b[2][NB], stale_n[2], stale_b[2][NB];   /* [the CPU that saw it] */
typedef struct { uint64_t wt, rt[2]; uint8_t w, es; } wword;   /* es: CPUs that saw this write early */
static wword *ww;
static uint64_t q_cut[8], q_n, q_hot, q_cyc, q_small;   /* scheduler counters (krp_quantum, from krsched.c) */
static uint64_t q_wl, q_pieces;   /* logged stores, slave pieces run for them */

void krp_qend(uint32_t s, int cause, int small, int nlog, int npieces)
{
	slice_n = s;
	q_wl += (uint64_t)nlog;
	q_pieces += (uint64_t)npieces;
	q_n++;
	q_cyc += s;
	q_cut[cause & 7]++;
	if (small == 1)
		q_small++;
	else if (small == 2)
		q_hot++;
}

static int page_of(int rg, uint32_t addr)
{
	return (rg == RG_LWRAM ? 4096 : 0) + (int)((addr & 0xFFFFF) >> 8);
}

static void ep_mem_read(int c, uint32_t addr, int size)
{
	episode *e = &ep[c];
	int i;
	if (!e->on || e->in_irq)
		return;
	if (addr - (e->cpc - 16) < 2 * e->n + 48)
		return;   /* fetches of the loop's own code (hooks, literals next to it are not what it waits on) */
	for (i = 0; i < e->nw; i++)
		if (e->wa[i] == addr)
			return;
	if (e->nw < 4) {
		const int rg = region(addr);
		e->wa[e->nw] = addr;
		e->wsz[e->nw++] = (uint8_t)size;
		if (rg == RG_HWRAM || rg == RG_LWRAM)
			wpoll[c][page_of(rg, addr)] = 1;
	}
}

static void ww_access(int src, int rg, uint32_t addr, int write, uint64_t t)
{
	wword *w;
	if (!ww && !(ww = (wword *)calloc(2 * 0x40000, sizeof(wword))))
		return;
	w = &ww[(rg == RG_LWRAM ? 0x40000 : 0) + ((addr & 0xFFFFF) >> 2)];
	if (write) {
		if (src < 2 && w->rt[1 - src] > t + 1) {   /* the other CPU read this word at a later time already */
			stale_n[1 - src]++;
			stale_b[1 - src][bucket(w->rt[1 - src] - 1 - t)]++;
			w->rt[1 - src] = 0;   /* one stale read per read */
		}
		w->wt = t + 1;
		w->w = (uint8_t)(src + 1);
		w->es = 0;
	} else if (src < 2) {
		if (w->w && w->w != src + 1 && w->w != 3 && w->wt > t + 1 && !(w->es & (1 << src))) {   /* written at a later time than this read */
			w->es |= (uint8_t)(1 << src);
			early_n[src]++;
			early_b[src][bucket(w->wt - 1 - t)]++;
		}
		if (w->rt[src] < t + 1)
			w->rt[src] = t + 1;
	}
}

/* a logged master store undone before the slave runs (the word forgets the master's write) and redone at its
   time (t: master cycles from the quantum start) */
void krp_wl(uint32_t addr, int low, int redo, uint32_t t)
{
	const int rg = low ? RG_LWRAM : RG_HWRAM;
	wword *w;
	if (!ww)
		return;
	if (redo) {
		ww_access(0, rg, addr, 1, gclk + t);
		return;
	}
	w = &ww[(rg == RG_LWRAM ? 0x40000 : 0) + ((addr & 0xFFFFF) >> 2)];
	w->w = 0;
	w->wt = 0;
	w->es = 0;
}

/* master register writes by address (the classification of the register cuts) */
#define RW_N 96
static uint32_t rw_addr[RW_N], rw_n[RW_N], rw_cut[RW_N], rw_used, rw_other;
void krp_regw(uint32_t addr, int cut)
{
	uint32_t i;
	addr &= 0x1FFFFFFF;
	for (i = 0; i < rw_used; i++)
		if (rw_addr[i] == addr)
			break;
	if (i == rw_used) {
		if (rw_used == RW_N) {
			rw_other++;
			return;
		}
		rw_addr[rw_used++] = addr;
	}
	rw_n[i]++;
	rw_cut[i] += cut != 0;
}

static void ep_mem_write(int src, uint32_t addr, int size, uint64_t t)
{
	int c, i;
	for (c = 0; c < 2; c++) {
		episode *e = &ep[c];
		if (!e->on)
			continue;
		for (i = 0; i < e->nw; i++)
			if (addr < e->wa[i] + e->wsz[i] && e->wa[i] < addr + (uint32_t)size) {
				e->lw = src == 2 ? WK_DMA : src != c ? WK_OTHER : e->in_irq || e->irqs ? WK_OWN_IRQ : WK_OWN;
				e->lw_t = t;
				break;
			}
	}
}

void krp_mem_kinds(uint64_t *plain, uint64_t *onchip_rd, uint64_t *device)
{
	int s, r, w;
	*plain = *onchip_rd = *device = 0;
	for (s = 0; s < 2; s++)
		for (r = 0; r < RG_N; r++)
			for (w = 0; w < 2; w++) {
				if (r == RG_HWRAM || r == RG_LWRAM || r == RG_BIOS)
					*plain += acc[s][r][w];
				else if (r == RG_ONCHIP && !w)
					*onchip_rd += acc[s][r][w];
				else
					*device += acc[s][r][w];
			}
}

void krp_mem(const void *ctx, uint32_t addr, int size, int write)
{
	const SH2_struct *sh = (const SH2_struct *)ctx;
	const int src = sh ? (sh->isslave ? 1 : 0) : 2;
	const int rg = region(addr);
	uint64_t t;
	acc[src][rg][write]++;
	if (rg == RG_V1REG || rg == RG_V1FB) {
		if (!write) {
			const int vis = yabsys.LineCount < yabsys.VBlankLineCount;
			v1rd[src][rg == RG_V1FB ? 2 : 0][vis]++;
			if (rg == RG_V1REG && (addr & 0x1E) == 0x10)
				v1rd[src][1][vis]++;
		}
	}
	t = sh ? now_cpu(sh) : now_any();
	{	/* busy-wait watch lists compare Work RAM addresses without their mirror bits */
		uint32_t ca = addr;
		if (rg == RG_HWRAM)
			ca = 0x06000000 | (addr & 0xFFFFF);
		else if (rg == RG_LWRAM)
			ca = 0x00200000 | (addr & 0xFFFFF);
		else if (rg != RG_ONCHIP && rg != RG_CACHE && rg != RG_OTHER)
			ca = addr & 0x1FFFFFFF;
		if (src < 2 && !write)
			ep_mem_read(src, ca, size);
		if (write)
			ep_mem_write(src, ca, size, t);
	}
	if (rg == RG_HWRAM || rg == RG_LWRAM) {
		page *p;
		if (!pg && !(pg = (page *)calloc(8192, sizeof(page))))
			return;
		const int pn = page_of(rg, addr);
		p = &pg[pn];
		ww_access(src, rg, addr, write, t);
		if (write && src < 2) {   /* a write into a page the other CPU watches (cut / hot window) */
			const int o = 1 - src, a = wpoll[o][pn], b = wlearn[o][pn];
			wa_n[src]++;
			wa_poll[src] += a;
			wa_learn[src] += b;
			wa_any[src] += a | b;
		}
		if (!write && src < 2 && p->w && p->w != src + 1 && p->w != 3 && !(p->seen & (1 << src))) {
			const int a = wpoll[src][pn], b = wlearn[src][pn], k = t < p->wt - 1 + 65;
			xa_n[src][0]++;
			xa_poll[src][0] += a;
			xa_learn[src][0] += b;
			xa_any[src][0] += a | b;
			xa_n[src][1] += k;
			xa_poll[src][1] += a & k;
			xa_learn[src][1] += b & k;
			xa_any[src][1] += (a | b) & k;
			wlearn[src][pn] = 1;
			xpage[src][pn]++;
		}
		if (write) {
			if (src < 2 && (p->rpend & (1 << (1 - src))) && p->rt[1 - src]) {
				const uint64_t r = p->rt[1 - src] - 1;
				if (t >= r)
					xw[src][bucket(t - r)]++;
				else
					xw_neg[src]++;
			}
			p->rpend = 0;
			p->w = (uint8_t)(src + 1);
			p->wt = t + 1;
			p->seen = 0;
		} else if (src < 2) {
			if (p->w && p->w != src + 1 && !(p->seen & (1 << src))) {
				const uint64_t w = p->wt - 1;
				if (t >= w)
					xr[p->w - 1][src][bucket(t - w)]++;
				else
					xr_neg[p->w - 1][src]++;
				p->seen |= (uint8_t)(1 << src);
			}
			p->rt[src] = t + 1;
			p->rpend |= (uint8_t)(1 << src);
		}
	}
}

void krp_jit_mem(int region_, int write, uint64_t n)
{
	jit_inline[region_ & 1][write & 1] += n;
}

/* ---- VDP1 ---- */
static uint64_t v1cmd[17], v1cyc[17], v1walks;
void krp_vdp1_cmd(int t, int cyc)
{
	t = t < 0 || t > 16 ? 16 : t;
	v1cmd[t]++;
	v1cyc[t] += (uint64_t)(cyc > 0 ? cyc : 0);
}
void krp_vdp1_walk(void)
{
	v1walks++;
}

/* ---- blocks (pc | cpu) ---- */
#define BT_BITS 16
#define BT_N (1u << BT_BITS)
typedef struct {
	uint32_t key;          /* pc | cpu (pc is even), 0 = free */
	uint16_t n;
	uint8_t cls, pad;
	uint64_t runs, cyc, disp;                         /* core 10: runs, cycles; core 12: dispatcher entries */
	uint64_t own, stub, calls, entries, sh2;          /* core 12 x86 simulator: PowerPC instructions, ... */
	/* loops */
	uint64_t eps, iters, lcyc, dur, icyc, maxdur, cause[WK_N];   /* lcyc: in the loop body; dur: entry to exit */
	uint32_t wa[4];
	uint8_t wsz[4], nw;
} blk;
static blk *bt;
static uint32_t bt_used;
static uint64_t cpu_cyc[2];

static blk *bt_get(uint32_t key)
{
	uint32_t h;
	if (!bt && !(bt = (blk *)calloc(BT_N, sizeof(blk))))
		return NULL;
	h = (key * 2654435761u) >> (32 - BT_BITS);
	for (;;) {
		blk *b = &bt[h];
		if (b->key == key)
			return b;
		if (!b->key) {
			if (bt_used >= BT_N - BT_N / 8)
				return NULL;
			bt_used++;
			b->key = key;
			return b;
		}
		h = (h + 1) & (BT_N - 1);
	}
}

static void ep_close(int c, uint64_t t, int why)
{
	episode *e = &ep[c];
	blk *l = (blk *)e->loop;
	int cause = why, i;
	if (l) {
		const uint64_t dur = t > e->t0 ? t - e->t0 : 0;
		if (cause == WK_NONE) {
			int hw = 0, frt = 0;
			for (i = 0; i < e->nw; i++) {
				const int r = region(e->wa[i]);
				if (r == RG_ONCHIP && (e->wa[i] & 0x1FE) == 0x010)
					frt = 1;   /* FTCSR / TIER (FRT flags) */
				else if (r == RG_SCUREG || r == RG_V1REG || r == RG_V2REG || r == RG_SMPC || r == RG_CS2 ||
					 r == RG_SCSPREG || r == RG_ONCHIP)
					hw = 1;
			}
			if (e->lw)
				cause = e->lw;
			else if (frt && ep_ic[c])
				cause = WK_FRT_IC;
			else if (hw)
				cause = WK_HWREG;
			else if (e->irqs)
				cause = WK_IRQ_OTHER;
		}
		l->eps++;
		l->iters += e->iters;
		l->lcyc += e->body;
		l->dur += dur;
		l->icyc += e->irq_cyc;
		if (dur > l->maxdur)
			l->maxdur = dur;
		l->cause[cause]++;
		if (!l->nw && e->nw) {
			l->nw = (uint8_t)e->nw;
			memcpy(l->wa, e->wa, sizeof(l->wa));
			memcpy(l->wsz, e->wsz, sizeof(l->wsz));
		}
	}
	memset(e, 0, sizeof(*e));
}

static void ep_irq(int c, uint64_t t)
{
	episode *e = &ep[c];
	if (!e->on)
		return;
	if (!e->in_irq) {
		e->in_irq = 1;
		e->irq_t = t;
	}
	e->irqs++;
}

static uint32_t canon_pc(uint32_t pc)
{
	const uint32_t a = pc & 0x1FFFFFFF;
	if (a >= 0x06000000 && a < 0x08000000)
		return 0x06000000 | (a & 0xFFFFF);
	if (a >= 0x00200000 && a < 0x00300000)
		return 0x00200000 | (a & 0xFFFFF);
	return a;
}

/* a block (not a table call) is about to run: busy-wait episode transitions at its start */
void krp_enter(const void *p, uint32_t pc, int n, int cls, uint32_t c0)
{
	const SH2_struct *sh = (const SH2_struct *)p;
	const int c = sh->isslave ? 1 : 0;
	const uint64_t t = gclk + (uint32_t)(c0 - cpu_c0[c]);
	episode *e = &ep[c];
	if (e->on) {
		if (pc == e->pc) {
			e->iters++;
			if (e->in_irq) {
				e->irq_cyc += t - e->irq_t;
				e->in_irq = 0;
			}
			return;
		}
		if (e->in_irq) {
			if (t - e->irq_t > 200000)
				ep_close(c, e->irq_t, WK_IRQ_NORET);
			return;
		}
		if (pc > e->pc && pc < e->pc + 2 * e->n)
			return;   /* the loop's own body entered past its start (after a hook) */
		ep_close(c, t, WK_NONE);
	}
	if (cls == 2) {   /* a busy-wait loop starts */
		blk *b = bt_get((pc & ~1u) | (uint32_t)c);
		if (!b)
			return;
		e->on = 1;
		e->pc = pc;
		e->cpc = canon_pc(pc);
		e->n = (uint32_t)n;
		e->t0 = t;
		e->iters = 1;
		e->loop = b;
		ep_ic[c] = 0;
	}
}

/* a block (cls > 0) or a table call (cls < 0) ran from cycle c0 to c1 */
void krp_block(const void *p, uint32_t pc, int n, int cls, uint32_t c0, uint32_t c1)
{
	const SH2_struct *sh = (const SH2_struct *)p;
	const int c = sh->isslave ? 1 : 0;
	episode *e = &ep[c];
	blk *b = bt_get((pc & ~1u) | (uint32_t)c);
	if (b) {
		b->n = (uint16_t)n;
		if (cls > 0)
			b->cls = (uint8_t)cls;
		b->runs++;
		b->cyc += c1 - c0;
	}
	cpu_cyc[c] += c1 - c0;
	if (e->on && !e->in_irq && pc >= e->pc && pc < e->pc + 2 * e->n)
		e->body += c1 - c0;
}

void krp_dispatch(const void *p, uint32_t pc, int n)
{
	const SH2_struct *sh = (const SH2_struct *)p;
	blk *b = bt_get((pc & ~1u) | (sh->isslave ? 1u : 0u));
	if (b) {
		b->n = (uint16_t)n;
		b->disp++;
	}
}

/* ---- recompiler cost per kind (x86 simulator, krppc_host_sim.c folds its per-word counts here) ---- */
#ifdef KRONOS_SH2PPC
#include "krppc_kind.h"
static uint64_t k_sh2[KRK_COUNT], k_own[KRK_COUNT], k_stub[KRK_COUNT], k_calls[KRK_COUNT];
static uint64_t j_own_noinsn, j_stub_noinsn, j_calls_noinsn;
void krp_jit_word(uint32_t owner, int kind, int first, int entry, uint64_t own, uint64_t stub, uint64_t calls)
{
	blk *b = owner ? bt_get(owner) : NULL;
	if (kind > 0 && kind < KRK_COUNT) {
		k_own[kind] += own;
		k_stub[kind] += stub;
		k_calls[kind] += calls;
		if (first)
			k_sh2[kind] += own;
	} else {
		j_own_noinsn += own;
		j_stub_noinsn += stub;
		j_calls_noinsn += calls;
	}
	if (b) {
		b->own += own;
		b->stub += stub;
		b->calls += calls;
		if (entry)
			b->entries += own;
		if (first && kind > 0)
			b->sh2 += own;
	}
}

/* coarse categories of the SH-2 instruction kinds */
enum { KC_ALU, KC_FLAG, KC_BRANCH, KC_LOAD, KC_LIT, KC_STORE, KC_RMW, KC_MUL, KC_SYS, KC_N };
static const char *const kc_name[KC_N] = { "alu", "flag", "branch", "load", "literal", "store", "rmw", "mul_mac",
	"system" };
static int kind_cat(int k)
{
	const char *n = krppc_kind_name[k];
	if (!n)
		return KC_SYS;
	if (!strcmp(n, "bf") || !strcmp(n, "bfs") || !strcmp(n, "bt") || !strcmp(n, "bts") || !strcmp(n, "bra") ||
	    !strcmp(n, "braf") || !strcmp(n, "bsr") || !strcmp(n, "bsrf") || !strcmp(n, "jmp") || !strcmp(n, "jsr") ||
	    !strcmp(n, "rts") || !strcmp(n, "rte"))
		return KC_BRANCH;
	if (!strcmp(n, "movwi") || !strcmp(n, "movli"))
		return KC_LIT;
	if (!strncmp(n, "cmp", 3) || !strcmp(n, "tst") || !strcmp(n, "tsti") || !strcmp(n, "clrt") ||
	    !strcmp(n, "sett") || !strcmp(n, "movt") || !strcmp(n, "dt") || !strncmp(n, "div", 3))
		return KC_FLAG;
	if (!strcmp(n, "tstm") || !strcmp(n, "andm") || !strcmp(n, "orm") || !strcmp(n, "xorm") || !strcmp(n, "tas"))
		return KC_RMW;
	if (!strncmp(n, "mul", 3) || !strcmp(n, "muls") || !strcmp(n, "mulu") || !strncmp(n, "dmul", 4) ||
	    !strncmp(n, "mac", 3) || !strcmp(n, "clrmac") || !strcmp(n, "ldsmach") || !strcmp(n, "ldsmacl") ||
	    !strcmp(n, "stsmach") || !strcmp(n, "stsmacl"))
		return KC_MUL;
	if (!strncmp(n, "mov", 3) && strlen(n) >= 5 && (n[3] == 'b' || n[3] == 'w' || n[3] == 'l')) {
		/* movXl* movXp: loads; movXs* movXm: stores */
		if (n[4] == 'l' || n[4] == 'p')
			return KC_LOAD;
		if (n[4] == 's' || n[4] == 'm')
			return KC_STORE;
	}
	if (!strncmp(n, "ldc", 3) || !strncmp(n, "stc", 3) || !strncmp(n, "lds", 3) || !strncmp(n, "sts", 3) ||
	    !strcmp(n, "trapa") || !strcmp(n, "sleep") || !strcmp(n, "nop") || !strcmp(n, "undecoded"))
		return KC_SYS;
	return KC_ALU;
}
#endif   /* KRONOS_SH2PPC */

/* ---- report ---- */
static void outf(void (*out)(const char *), const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
static void outf(void (*out)(const char *), const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	out(buf);
}

static int cmp_u64_desc(const void *a, const void *b)
{
	const uint64_t x = **(const uint64_t *const *)a, y = **(const uint64_t *const *)b;
	return x < y ? 1 : x > y ? -1 : 0;
}

extern void krppc_probe_fold(void) __attribute__((weak));

void krp_reset(void)
{
	memset(raise_n, 0, sizeof(raise_n));
	memset(notify_n, 0, sizeof(notify_n));
	memset(ic_n, 0, sizeof(ic_n));
	memset(scu_n, 0, sizeof(scu_n));
	memset(ist, 0, sizeof(ist));
	memset(acc, 0, sizeof(acc));
	memset(v1rd, 0, sizeof(v1rd));
	memset(jit_inline, 0, sizeof(jit_inline));
	memset(xr, 0, sizeof(xr));
	memset(xr_neg, 0, sizeof(xr_neg));
	memset(xw, 0, sizeof(xw));
	memset(xw_neg, 0, sizeof(xw_neg));
	memset(xa_n, 0, sizeof(xa_n));
	memset(xa_poll, 0, sizeof(xa_poll));
	memset(xa_learn, 0, sizeof(xa_learn));
	memset(xa_any, 0, sizeof(xa_any));
	memset(wa_n, 0, sizeof(wa_n));
	memset(wa_poll, 0, sizeof(wa_poll));
	memset(wa_learn, 0, sizeof(wa_learn));
	memset(wa_any, 0, sizeof(wa_any));
	memset(early_n, 0, sizeof(early_n));
	memset(early_b, 0, sizeof(early_b));
	memset(stale_n, 0, sizeof(stale_n));
	memset(stale_b, 0, sizeof(stale_b));
	memset(q_cut, 0, sizeof(q_cut));
	q_n = q_hot = q_cyc = q_small = q_wl = q_pieces = 0;
	rw_used = rw_other = 0;
	memset(rw_n, 0, sizeof(rw_n));
	memset(rw_cut, 0, sizeof(rw_cut));
	memset(v1cmd, 0, sizeof(v1cmd));
	memset(v1cyc, 0, sizeof(v1cyc));
	v1walks = 0;
#ifdef KRONOS_SH2PPC
	memset(k_sh2, 0, sizeof(k_sh2));
	memset(k_own, 0, sizeof(k_own));
	memset(k_stub, 0, sizeof(k_stub));
	memset(k_calls, 0, sizeof(k_calls));
	j_own_noinsn = j_stub_noinsn = j_calls_noinsn = 0;
#endif
	if (bt)
		memset(bt, 0, BT_N * sizeof(blk));
	bt_used = 0;
	cpu_cyc[0] = cpu_cyc[1] = 0;
	slices = 0;
	frames_seen = 0;
}

static const char *bname[NB] = { "32", "64", "128", "256", "512", "1k", "4k", "more" };

static void line_buckets(char *s, unsigned size, const uint64_t *b, double per)
{
	unsigned len = 0;
	int i;
	s[0] = 0;
	for (i = 0; i < NB && len < size; i++)
		len += snprintf(s + len, size - len, "%s%s:%.2f", i ? "," : "", bname[i], (double)b[i] / per);
}

typedef void (*krp_out)(const char *);

/* krp_report: interrupts raised, taken, SCU sources */
static void rep_ints(const char *L, double F, krp_out out)
{
	static const char *const isname[KRP_IS_N] = { "nmi", "irl", "divu", "dmac0", "dmac1", "wdt", "frt_ici",
		"frt_ocia", "frt_ovi" };
	char s[700];
	int c, i;
	unsigned len;

	/* interrupts */
	for (c = 0; c < 2; c++) {
		len = 0;
		s[0] = 0;
		for (i = 0; i < KRP_IS_N; i++)
			if (raise_n[c][i])
				len += snprintf(s + len, sizeof(s) - len, " %s=%.2f", isname[i], (double)raise_n[c][i] / F);
		outf(out, "PROBE %s int_raise %s%s notify=%.2f ic_from_m=%.2f ic_from_s=%.2f (per frame)", L, c ? "s" : "m", s,
		     (double)notify_n[c] / F, (double)ic_n[0][c] / F, (double)ic_n[1][c] / F);
	}
	len = 0;
	s[0] = 0;
	for (i = 0; i < 32; i++)
		if (scu_n[i])
			len += snprintf(s + len, sizeof(s) - len, " id%d=%.2f", i, (double)scu_n[i] / F);
	outf(out, "PROBE %s scu_set%s (per frame)", L, s);
	for (c = 0; c < 2; c++)
		for (i = 0; i < 128; i++) {
			const intstat *t = &ist[c][i];
			char b[200];
			if (!t->n)
				continue;
			line_buckets(b, sizeof(b), t->b, F);
			outf(out, "PROBE %s int_take %s v=%02x n=%.2f/f req_lat_avg=%.1f req_lat_max=%llu raise_lat_avg=%.1f "
			     "raise_lat_max=%llu req_lat/f %s", L, c ? "s" : "m", i, (double)t->n / F,
			     t->nreq ? (double)t->sreq / (double)t->nreq : 0.0, (unsigned long long)t->mreq,
			     (double)t->sraise / (double)t->n, (unsigned long long)t->mraise, b);
		}
}

/* krp_report: reads and writes of the pages of the other CPU */
static void rep_cross(const char *L, double F, krp_out out)
{
	int c, i;

	/* cross-CPU pages */
	{
		static const char *wn[3] = { "m", "s", "dma" };
		int w;
		for (w = 0; w < 3; w++)
			for (c = 0; c < 2; c++) {
				uint64_t tot = xr_neg[w][c];
				char b[200];
				if (w == c)
					continue;
				for (i = 0; i < NB; i++)
					tot += xr[w][c][i];
				line_buckets(b, sizeof(b), xr[w][c], F);
				outf(out, "PROBE %s xread %s->%s n=%.2f/f same_slice_earlier=%.2f/f by_gap/f %s", L, wn[w], wn[c],
				     (double)tot / F, (double)xr_neg[w][c] / F, b);
			}
		for (c = 0; c < 2; c++) {
			uint64_t tot = xw_neg[c];
			char b[200];
			for (i = 0; i < NB; i++)
				tot += xw[c][i];
			line_buckets(b, sizeof(b), xw[c], F);
			outf(out, "PROBE %s xwrite %s_after_%s_read n=%.2f/f same_slice_earlier=%.2f/f by_gap/f %s", L,
			     c ? "s" : "m", c ? "m" : "s", (double)tot / F, (double)xw_neg[c] / F, b);
		}
	}
}

/* krp_report: the scheduler: watch set, exchanges, quanta */
static void rep_sched(const char *L, unsigned frames, double F, krp_out out)
{
	int c, i;

	/* the scheduler: watch-set coverage, out-of-order exchanges, quanta */
	{
		int np[2] = { 0, 0 }, nl[2] = { 0, 0 };
		char b1[200], b2[200];
		for (i = 0; i < 8192; i++)
			for (c = 0; c < 2; c++) {
				np[c] += wpoll[c][i];
				nl[c] += wlearn[c][i];
			}
		for (c = 0; c < 2; c++) {
			outf(out, "PROBE %s watch %s pages_poll=%d pages_learned=%d xread_from_%s=%.2f/f poll=%.2f learned=%.2f "
			     "any=%.2f gap64: n=%.2f poll=%.2f learned=%.2f any=%.2f writes_by_%s=%.0f/f into_poll=%.2f "
			     "into_learned=%.2f into_any=%.2f", L, c ? "s" : "m", np[c], nl[c], c ? "m" : "s",
			     (double)xa_n[c][0] / F, (double)xa_poll[c][0] / F, (double)xa_learn[c][0] / F,
			     (double)xa_any[c][0] / F, (double)xa_n[c][1] / F, (double)xa_poll[c][1] / F,
			     (double)xa_learn[c][1] / F, (double)xa_any[c][1] / F, c ? "m" : "s", (double)wa_n[1 - c] / F,
			     (double)wa_poll[1 - c] / F, (double)wa_learn[1 - c] / F, (double)wa_any[1 - c] / F);
			line_buckets(b1, sizeof(b1), early_b[c], F);
			line_buckets(b2, sizeof(b2), stale_b[c], F);
			{	/* the pages with >= 0.5 exchanges per frame to this CPU: a seed list (bench watch=) */
				unsigned l3 = 0;
				char sl[700];
				sl[0] = 0;
				for (i = 0; i < 8192 && l3 < sizeof(sl) - 16; i++)
					if (xpage[c][i] * 2 >= frames)
						l3 += snprintf(sl + l3, sizeof(sl) - l3, "%s%c%08x", l3 ? "," : "", c ? 's' : 'm',
							       i < 4096 ? 0x06000000u + ((unsigned)i << 8) : 0x00200000u + ((unsigned)(i - 4096) << 8));
				outf(out, "PROBE %s seed %s %s", L, c ? "s" : "m", sl[0] ? sl : "-");
			}
			outf(out, "PROBE %s ooo %s early=%.2f/f by_gap/f %s stale=%.2f/f by_gap/f %s", L, c ? "s" : "m",
			     (double)early_n[c] / F, b1, (double)stale_n[c] / F, b2);
		}
#ifdef KRONOS_SCHED
		if (q_n)
			outf(out, "PROBE %s quanta n=%.1f/f avg=%.1f cut_ic=%.2f/f cut_reg=%.2f/f cut_watch=%.2f/f q32_dma=%.1f/f "
			     "q32_hot=%.1f/f", L, (double)q_n / F, (double)q_cyc / (double)q_n, (double)q_cut[KR_CUT_IC] / F,
			     (double)q_cut[KR_CUT_REG] / F, (double)q_cut[KR_CUT_WATCH] / F, (double)q_small / F,
			     (double)q_hot / F);
		if (q_n)
			outf(out, "PROBE %s m2a wlog=%.1f/f pieces=%.1f/f fallback_cut=%.2f/f", L, (double)q_wl / F,
			     (double)q_pieces / F, (double)q_cut[KR_CUT_WATCH] / F);
#endif
		if (rw_used) {	/* master register writes, most frequent first: address=writes/f(cut/f) */
			char rb[900];
			unsigned l = 0, k, used[RW_N] = { 0 };
			for (k = 0; k < rw_used && l < sizeof(rb) - 48; k++) {
				uint32_t j, best = RW_N;
				for (j = 0; j < rw_used; j++)
					if (!used[j] && (best == RW_N || rw_n[j] > rw_n[best]))
						best = j;
				used[best] = 1;
				l += snprintf(rb + l, sizeof(rb) - l, " %07x=%.2f(%.2f)", (unsigned)rw_addr[best],
					      (double)rw_n[best] / F, (double)rw_cut[best] / F);
			}
			outf(out, "PROBE %s regw other=%u%s", L, (unsigned)rw_other, rb);
		}
	}
}

/* krp_report: memory through C and inline, VDP1 */
static void rep_mem(const char *L, double F, krp_out out)
{
	char s[700];
	int c, i;
	unsigned len;

	/* memory through C, per source and region */
	for (c = 0; c < 3; c++) {
		static const char *sn[3] = { "m", "s", "dma" };
		len = 0;
		s[0] = 0;
		for (i = 0; i < RG_N; i++)
			if (acc[c][i][0] || acc[c][i][1])
				len += snprintf(s + len, sizeof(s) - len, " %s=%.0f/%.0f", rg_name[i], (double)acc[c][i][0] / F,
						(double)acc[c][i][1] / F);
		outf(out, "PROBE %s mem_c %s%s (reads/writes per frame)", L, sn[c], s);
	}
	outf(out, "PROBE %s mem_inline hwram=%.0f/%.0f lwram=%.0f/%.0f (generated code, reads/writes per frame)", L,
	     (double)jit_inline[0][0] / F, (double)jit_inline[0][1] / F, (double)jit_inline[1][0] / F,
	     (double)jit_inline[1][1] / F);
	/* VDP1 */
	for (c = 0; c < 3; c++)
		if (v1rd[c][0][0] + v1rd[c][0][1] + v1rd[c][2][0] + v1rd[c][2][1])
			outf(out, "PROBE %s v1read %s regs_vis=%.2f regs_vbl=%.2f edsr_vis=%.2f edsr_vbl=%.2f fb_vis=%.2f "
			     "fb_vbl=%.2f (per frame)", L, c == 0 ? "m" : c == 1 ? "s" : "dma", (double)v1rd[c][0][1] / F,
			     (double)v1rd[c][0][0] / F, (double)v1rd[c][1][1] / F, (double)v1rd[c][1][0] / F,
			     (double)v1rd[c][2][1] / F, (double)v1rd[c][2][0] / F);
	{
		uint64_t n = 0, cy = 0;
		len = 0;
		s[0] = 0;
		for (i = 0; i <= 16; i++) {
			n += v1cmd[i];
			cy += v1cyc[i];
			if (v1cmd[i])
				len += snprintf(s + len, sizeof(s) - len, " t%d=%.1f/%.0f", i, (double)v1cmd[i] / F,
						(double)v1cyc[i] / (double)v1cmd[i]);
		}
		outf(out, "PROBE %s vdp1 walks=%.1f/f cmds=%.1f/f cyc_per_cmd=%.1f (type=cmds/f/cycles per cmd;16=skip)%s",
		     L, (double)v1walks / F, (double)n / F, n ? (double)cy / (double)n : 0.0, s);
	}
}

/* krp_report: busy-wait loops */
static void rep_loops(const char *L, double F, krp_out out)
{
	int i, k;

	/* loops, by cycles in the loop */
	{
		uint64_t *idx[64];
		int nl = 0;
		uint32_t h;
		for (h = 0; h < BT_N; h++)
			if (bt[h].key && bt[h].eps) {
				if (nl < 64)
					idx[nl++] = &bt[h].lcyc;
				else {
					int m = 0;
					for (i = 1; i < nl; i++)
						if (*idx[i] < *idx[m])
							m = i;
					if (bt[h].lcyc > *idx[m])
						idx[m] = &bt[h].lcyc;
				}
			}
		qsort(idx, nl, sizeof(idx[0]), cmp_u64_desc);
		{
			uint64_t tot[2] = { 0, 0 };
			for (h = 0; h < BT_N; h++)
				if (bt[h].key && bt[h].eps)
					tot[bt[h].key & 1] += bt[h].lcyc;
			outf(out, "PROBE %s loops_total m=%.1f%% s=%.1f%% (busy-wait loop cycles / the CPU's block cycles) "
			     "m=%.0f/f s=%.0f/f", L, cpu_cyc[0] ? 100.0 * tot[0] / cpu_cyc[0] : 0.0,
			     cpu_cyc[1] ? 100.0 * tot[1] / cpu_cyc[1] : 0.0, (double)tot[0] / F, (double)tot[1] / F);
		}
		for (k = 0; k < nl && k < 16; k++) {
			const blk *b = (const blk *)((const char *)idx[k] - offsetof(blk, lcyc));
			const int cp = b->key & 1;
			char ca[200], wa[160];
			unsigned l2 = 0;
			ca[0] = wa[0] = 0;
			for (i = 0; i < WK_N; i++)
				if (b->cause[i])
					l2 += snprintf(ca + l2, sizeof(ca) - l2, "%s%s:%llu", l2 ? "," : "", wk_name[i],
						       (unsigned long long)b->cause[i]);
			l2 = 0;
			for (i = 0; i < b->nw; i++)
				l2 += snprintf(wa + l2, sizeof(wa) - l2, "%s%08x.%d:%s", i ? "," : "", (unsigned)b->wa[i], b->wsz[i],
					       rg_name[region(b->wa[i])]);
			outf(out, "PROBE %s loop %s pc=%08x n=%u cyc=%.0f/f share=%.1f%% eps=%.2f/f iters/ep=%.1f "
			     "wake_avg=%.0f wake_max=%llu irq_cyc=%.0f/f polled=%s wake=%s", L, cp ? "s" : "m",
			     (unsigned)(b->key & ~1u), b->n, (double)b->lcyc / F, cpu_cyc[cp] ? 100.0 * b->lcyc / cpu_cyc[cp] : 0.0,
			     (double)b->eps / F, b->eps ? (double)b->iters / b->eps : 0.0,
			     b->eps ? (double)b->dur / b->eps : 0.0, (unsigned long long)b->maxdur,
			     (double)b->icyc / F, wa[0] ? wa : "-", ca);
		}
	}
}

/* krp_report: blocks by cycles and by PowerPC instructions */
static void rep_blocks(const char *L, double F, krp_out out)
{
	int k;

	/* blocks: by cycles (core 10) and by PowerPC instructions (core 12 x86) */
	{
		static uint64_t *idx[BT_N];
		int nb = 0, which;
		uint32_t h;
		for (which = 0; which < 2; which++) {
			const size_t off = which ? offsetof(blk, own) : offsetof(blk, cyc);
			uint64_t tot = 0, run = 0, totx = 0, sh2 = 0, own = 0, stub = 0, calls = 0, ent = 0, disp = 0;
			int n50 = 0, n80 = 0, n90 = 0;
			nb = 0;
			for (h = 0; h < BT_N; h++)
				if (bt[h].key) {
					const uint64_t v = *(const uint64_t *)((const char *)&bt[h] + off) + (which ? bt[h].stub : 0);
					if (!v)
						continue;
					idx[nb++] = (uint64_t *)((char *)&bt[h] + off);
					tot += v;
					sh2 += bt[h].sh2;
					own += bt[h].own;
					stub += bt[h].stub;
					calls += bt[h].calls;
					ent += bt[h].entries;
					disp += bt[h].disp;
				}
			if (!nb)
				continue;
			qsort(idx, nb, sizeof(idx[0]), cmp_u64_desc);
			for (k = 0; k < nb; k++) {
				const blk *b = (const blk *)((const char *)idx[k] - off);
				run += *idx[k] + (which ? b->stub : 0);
				if (!n50 && run * 2 >= tot)
					n50 = k + 1;
				if (!n80 && run * 10 >= tot * 8)
					n80 = k + 1;
				if (!n90 && run * 10 >= tot * 9)
					n90 = k + 1;
				if (k == 49)
					totx = run;
			}
			if (nb < 50)
				totx = run;
			if (!which)
				outf(out, "PROBE %s blocks_cyc n=%d top50=%.1f%% n50=%d n80=%d n90=%d", L, nb,
				     tot ? 100.0 * totx / tot : 0.0, n50, n80, n90);
			else
				outf(out, "PROBE %s blocks_ppc n=%d top50=%.1f%% n50=%d n80=%d n90=%d sh2=%.0f/f own=%.0f/f "
				     "stub=%.0f/f calls=%.0f/f entries=%.0f/f disp=%.0f/f linked=%.0f/f ppc_per_sh2=%.2f", L, nb,
				     tot ? 100.0 * totx / tot : 0.0, n50, n80, n90, (double)sh2 / F, (double)own / F,
				     (double)stub / F, (double)calls / F, (double)ent / F, (double)disp / F,
				     (double)(ent > disp ? ent - disp : 0) / F, sh2 ? (double)(own + stub) / sh2 : 0.0);
			for (k = 0; k < nb && k < 50; k++) {
				const blk *b = (const blk *)((const char *)idx[k] - off);
				if (!which)
					outf(out, "PROBE %s blk_cyc %d %s pc=%08x n=%u cls=%u runs=%.1f/f cyc=%.0f/f share=%.2f%% "
					     "cyc_per_run=%.1f", L, k + 1, (b->key & 1) ? "s" : "m", (unsigned)(b->key & ~1u), b->n,
					     b->cls, (double)b->runs / F, (double)b->cyc / F, tot ? 100.0 * b->cyc / tot : 0.0,
					     b->runs ? (double)b->cyc / b->runs : 0.0);
				else
					outf(out, "PROBE %s blk_ppc %d %s pc=%08x n=%u sh2=%.0f/f own=%.0f/f stub=%.0f/f calls=%.0f/f "
					     "entries=%.1f/f disp=%.1f/f share=%.2f%% ppc_per_sh2=%.2f", L, k + 1,
					     (b->key & 1) ? "s" : "m", (unsigned)(b->key & ~1u), b->n, (double)b->sh2 / F,
					     (double)b->own / F, (double)b->stub / F, (double)b->calls / F, (double)b->entries / F,
					     (double)b->disp / F, tot ? 100.0 * (b->own + b->stub) / tot : 0.0,
					     b->sh2 ? (double)(b->own + b->stub) / b->sh2 : 0.0);
			}
		}
	}
}

#ifdef KRONOS_SH2PPC
/* krp_report: the cost of the recompiler by kind of SH-2 instruction */
static void rep_jit(const char *L, double F, krp_out out)
{
	int i, k;

	/* recompiler cost by category of SH-2 instruction */
	{
		uint64_t cs[KC_N] = { 0 }, co[KC_N] = { 0 }, cst[KC_N] = { 0 }, cc[KC_N] = { 0 }, tsh2 = 0;
		for (k = 1; k < KRK_COUNT; k++) {
			const int g = kind_cat(k);
			cs[g] += k_sh2[k];
			co[g] += k_own[k];
			cst[g] += k_stub[k];
			cc[g] += k_calls[k];
			tsh2 += k_sh2[k];
		}
		if (tsh2) {
			for (i = 0; i < KC_N; i++)
				outf(out, "PROBE %s jit_cat %s sh2=%.0f/f (%.1f%%) ppc_own=%.2f ppc_stub=%.2f c_calls=%.3f per sh2 insn",
				     L, kc_name[i], (double)cs[i] / F, 100.0 * cs[i] / tsh2, cs[i] ? (double)co[i] / cs[i] : 0.0,
				     cs[i] ? (double)cst[i] / cs[i] : 0.0, cs[i] ? (double)cc[i] / cs[i] : 0.0);
			outf(out, "PROBE %s jit_noinsn own=%.0f/f stub=%.0f/f calls=%.0f/f (block exits / cold code)", L,
			     (double)j_own_noinsn / F, (double)j_stub_noinsn / F, (double)j_calls_noinsn / F);
			/* the 16 kinds with the most PowerPC instructions */
			{
				int used[KRK_COUNT] = { 0 }, r;
				uint64_t tp = j_own_noinsn + j_stub_noinsn;
				for (k = 1; k < KRK_COUNT; k++)
					tp += k_own[k] + k_stub[k];
				for (r = 0; r < 16; r++) {
					int best = -1;
					for (k = 1; k < KRK_COUNT; k++)
						if (!used[k] && k_sh2[k] &&
						    (best < 0 || k_own[k] + k_stub[k] > k_own[best] + k_stub[best]))
							best = k;
					if (best < 0)
						break;
					used[best] = 1;
					outf(out, "PROBE %s jit_kind %s sh2=%.0f/f ppc_own=%.2f ppc_stub=%.2f c_calls=%.3f per insn "
					     "share=%.1f%%", L, krppc_kind_name[best], (double)k_sh2[best] / F,
					     (double)k_own[best] / k_sh2[best], (double)k_stub[best] / k_sh2[best],
					     (double)k_calls[best] / k_sh2[best],
					     tp ? 100.0 * (k_own[best] + k_stub[best]) / tp : 0.0);
				}
			}
		}
	}
}

#endif
void krp_report(const char *L, unsigned frames, void (*out)(const char *))
{
	const double F = frames ? (double)frames : 1.0;

	if (krppc_probe_fold)
		krppc_probe_fold();
	outf(out, "PROBE %s clk frames=%u slices=%.1f/f cyc_m=%.0f/f cyc_s=%.0f/f (block-run cycles, core 10)", L, frames,
	     (double)slices / F, (double)cpu_cyc[0] / F, (double)cpu_cyc[1] / F);
	rep_ints(L, F, out);
	rep_cross(L, F, out);
	rep_sched(L, frames, F, out);
	rep_mem(L, F, out);
	if (!bt) {
		krp_reset();
		return;
	}
	rep_loops(L, F, out);
	rep_blocks(L, F, out);
#ifdef KRONOS_SH2PPC
	rep_jit(L, F, out);
#endif
	krp_reset();
}
