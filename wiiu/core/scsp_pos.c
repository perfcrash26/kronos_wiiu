/*  Wii U port of Kronos: the sound frame beside the emulation frame while SOUND_REQ is unmasked (B9b-2, key scsppos).
    What it does and why: wiiu/include/krsndpos.h. Hooks: krhooks.h KR_SCSP_POS*, KR_SCSP_SND_TAG (scsp.c, scspdsp.c,
    yabause.c, wiiu/sched/krsched.c); the memory map's entries in scsp_map.c.

    Threads: core 1 (the emulation thread) owns everything here except what the sound thread writes during its
    frame: the request stamps (req, nreq), its step count kr_sp_done and the ever bitmap (kr_sp_ever, kr_sp_first).
    The sound thread publishes a stamp before its count of requests, and that count before its step count; core 1
    reads them the other way round, so a step count P means every request stamped below P is visible.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#include <string.h>
#include "scsp.h"
#include "scu.h"
#include "threads.h"
#include "krhooks.h"

int kr_scsp_pos;
volatile int kr_sp_req_on;
int kr_sp_acc_on;
volatile u32 kr_sp_done;
u8 kr_sp_ever[KR_SP_GRAN / 8];
unsigned kr_sp_first;
kr_sp_stats_t kr_sp_st;

/* requests of this sound frame: their stamps (the sound thread's kr_sp_done when raised), the next to deliver */
static u32 req[KR_SP_REQ_MAX];
static volatile u32 nreq;
static u32 next_req;
static u32 nsamp;		/* 256-cycle steps (samples) in this sound frame */

/* the write log, the granules it holds, the granules read early (a list to check and clear them at the sync) */
static kr_sp_ent wlog[KR_SP_LOG_MAX];
static int nlog;
static u8 logged[KR_SP_GRAN / 8];
static u8 rd[KR_SP_GRAN / 8];
static u32 rdl[KR_SP_RD_MAX];
static int nrd;

/* ---- what the module calls outside ---- */
static void deliver_core(void)
{
	ScuSendSoundRequest();
}

static void apply_core(const kr_sp_ent *e)
{
	switch (e->kind) {
	case KR_SPW_B: SoundRamWriteByte(e->c, e->m, e->a, (u8)e->v); break;
	case KR_SPW_W: SoundRamWriteWord(e->c, e->m, e->a, (u16)e->v); break;
	case KR_SPW_L: SoundRamWriteLong(e->c, e->m, e->a, e->v); break;
	case KR_SPW_RB: scsp_w_b(e->c, e->m, e->a, (u8)e->v); break;
	default: scsp_w_w(e->c, e->m, e->a, (u16)e->v); break;
	}
}

static void idle_core(unsigned spins)
{
	if (spins < 64)
		return;		/* the sound thread runs ~9x faster than core 1: most waits are short */
	if (spins < 4096)
		YabThreadYield();
	else
		YabThreadUSleep(20);
}

kr_sp_ops_t kr_sp_ops = { deliver_core, apply_core, idle_core };

/* ---- granule bits ---- */
static INLINE int bit(const u8 *b, u32 g) { return (b[g >> 3] >> (g & 7)) & 1; }
static INLINE void set_bit(u8 *b, u32 g) { b[g >> 3] |= (u8)(1u << (g & 7)); }
static INLINE void clr_bit(u8 *b, u32 g) { b[g >> 3] &= (u8)~(1u << (g & 7)); }
static INLINE u32 gran(u32 a) { return (a & 0x7FFFF) >> 4; }
static INLINE u32 gran_alias(u32 a) { return (a & 0x1FFFF) >> 4; }

/* the granule of a (either alias) was written by the sound side, or holds a logged write */
static int gran_busy(u32 a)
{
	const u32 g = gran(a), h = gran_alias(a);
	return bit(kr_sp_ever, g) | bit(kr_sp_ever, h) | bit(logged, g) | bit(logged, h);
}

/* remember an early read of a's granule for the check at the sync; 0 when the list is full */
static int note_read(u32 a)
{
	const u32 g = gran(a), h = gran_alias(a);
	if (bit(rd, g) && bit(rd, h))
		return 1;
	if (nrd >= KR_SP_RD_MAX)
		return 0;
	set_bit(rd, g);
	set_bit(rd, h);
	rdl[nrd++] = g | (h << 16);
	return 1;
}

static int write_size(int kind)
{
	return kind == KR_SPW_B ? 1 : kind == KR_SPW_W ? 2 : 4;
}

/* ---- core 1 ---- */
void kr_sp_reset_run(void)
{
	memset(&kr_sp_st, 0, sizeof(kr_sp_st));
	memset(kr_sp_ever, 0, sizeof(kr_sp_ever));
	memset(logged, 0, sizeof(logged));
	memset(rd, 0, sizeof(rd));
	kr_sp_first = 0;
	nlog = nrd = 0;
	nreq = next_req = 0;
	kr_sp_req_on = kr_sp_acc_on = 0;
}

int kr_sp_frame_start(int deferrable, u64 cycles, int carry)
{
	const int mode = kr_scsp_pos;
	kr_sp_req_on = 0;
	kr_sp_acc_on = 0;
	if (++kr_sp_st.allframes == 60)
		kr_sp_st.first60 = kr_sp_first;
	if (!mode || !kr_scsp_sync)
		return 0;
	if (deferrable) {	/* P1 decides; mode 2 adds the log and clean reads to its overlap */
		kr_sp_acc_on = mode == KR_SP_P1ACC;
		return 0;
	}
	if (mode == KR_SP_P1ACC || carry != 0 || cycles % 256 != 0)
		return 0;	/* the sound thread's frame must be the CPU frame's, step for step */
	nsamp = (u32)(cycles / 256);
	nreq = 0;
	next_req = 0;
	kr_sp_done = 0;
	kr_sp_st.frames++;
	__sync_synchronize();
	kr_sp_req_on = 1;	/* the sound thread reads it after ScspAddCycles' post */
	if (mode == KR_SP_NOOVL)
		return 0;
	kr_sp_st.ovl++;
	kr_sp_acc_on = 1;
	return 1;
}

static void deliver(u32 d, int leftover)
{
	next_req++;
	if (leftover)
		kr_sp_st.leftover++;
	else {
		kr_sp_st.reqs++;
		kr_sp_st.delay += d;
	}
	kr_sp_ops.deliver();
}

void kr_sp_pos(u32 d, u32 ndec)
{
	const u32 smax = kr_sp_smax(d, nsamp, ndec);
	unsigned spins = 0;
	uint64_t t0 = 0;
	for (;;) {
		const u32 done = kr_sp_done;
		u32 n;
		__sync_synchronize();
		n = nreq;
		while (next_req < n && req[next_req] <= smax)
			deliver(d, 0);
		if (next_req < n || done == KR_SP_END || done > smax)
			break;	/* every request due by d is out */
		if (!spins) {
			kr_sp_st.posw++;
			if (krl_on)
				t0 = krl_now();
		}
		kr_sp_ops.idle(spins++);
	}
	if (spins) {
		kr_sp_st.posw_spins += spins;
		if (krl_on)
			krl_acc[KRL_SCSP_WAIT] += krl_now() - t0;
	}
}

void kr_sp_frame_end(void)
{
	if (kr_sp_req_on) {	/* the sound frame is done here (synced, or run before the frame) */
		const u32 n = nreq;
		while (next_req < n)
			deliver(0, 1);
	}
	kr_sp_req_on = 0;
	kr_sp_acc_on = 0;
}

int kr_sp_read(u32 a, int size)
{
	if (!kr_sp_acc_on)
		return 0;
	if (gran_busy(a) || gran_busy(a + size - 1) || !note_read(a) || !note_read(a + size - 1)) {
		kr_sp_st.waitr++;
		return 0;
	}
	kr_sp_st.clean++;
	return 1;
}

int kr_sp_write(struct SH2_struct_s *c, u8 *m, int kind, u32 a, u32 v)
{
	kr_sp_ent *e;
	if (!kr_sp_acc_on)
		return 0;
	if (kind >= KR_SPW_RB && (a & 0xFFE) != 0x42E)
		return 0;	/* registers: only MCIRE (clears MCIPD bits, raises nothing) waits in the log */
	if (nlog >= KR_SP_LOG_MAX) {
		kr_sp_st.logfull++;
		return 0;
	}
	e = &wlog[nlog++];
	e->a = a;
	e->v = v;
	e->c = c;
	e->m = m;
	e->kind = (u8)kind;
	if (kind < KR_SPW_RB) {
		const u32 last = a + write_size(kind) - 1;
		set_bit(logged, gran(a));
		set_bit(logged, gran_alias(a));
		set_bit(logged, gran(last));
		set_bit(logged, gran_alias(last));
	} else
		kr_sp_st.reglog++;
	kr_sp_st.logged++;
	return 1;
}

void kr_sp_synced(int at_end)
{
	int i;
	if (kr_sp_acc_on && !at_end)
		kr_sp_st.syncs++;
	/* before the log: its writes are the SH-2's, which never tag */
	for (i = 0; i < nrd; i++) {
		const u32 g = rdl[i] & 0xFFFF, h = rdl[i] >> 16;
		if (bit(kr_sp_ever, g) || bit(kr_sp_ever, h)) {
			kr_sp_st.miss++;	/* the sound side wrote it this frame: the early read may differ */
			kr_scsp_miss++;
		}
		clr_bit(rd, g);
		clr_bit(rd, h);
	}
	nrd = 0;
	if (!nlog)
		return;
	if ((unsigned)nlog > kr_sp_st.logmax)
		kr_sp_st.logmax = (unsigned)nlog;
	for (i = 0; i < nlog; i++)
		kr_sp_ops.apply(&wlog[i]);
	for (i = 0; i < nlog; i++)
		if (wlog[i].kind < KR_SPW_RB) {
			const u32 a = wlog[i].a, last = a + write_size(wlog[i].kind) - 1;
			clr_bit(logged, gran(a));
			clr_bit(logged, gran_alias(a));
			clr_bit(logged, gran(last));
			clr_bit(logged, gran_alias(last));
		}
	nlog = 0;
}

/* ---- sound thread ---- */
int kr_sp_sound_req(void)
{
	u32 n;
	if (!kr_sp_req_on || kr_sp_done == KR_SP_END)
		return 0;	/* not a positional frame, or raised by core 1 after the sound frame: at once */
	n = nreq;
	if (n >= KR_SP_REQ_MAX) {
		kr_sp_st.overflow++;
		return 0;
	}
	req[n] = kr_sp_done;
	__sync_synchronize();
	nreq = n + 1;
	return 1;
}

void kr_sp_sample_done(void)
{
	if (kr_sp_done == KR_SP_END)
		return;
	__sync_synchronize();
	kr_sp_done = kr_sp_done + 1;
}

void kr_sp_frame_done(void)
{
	__sync_synchronize();
	kr_sp_done = KR_SP_END;
}
