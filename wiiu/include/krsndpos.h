/*  Wii U port of Kronos: the sound frame beside the emulation frame while SOUND_REQ is unmasked (B9b-2,
    wiiu/core/scsp_pos.c; design scratch notes "B9b").

    Today (P1, scsp.c ScspFrameStart) a frame overlaps its sound frame only while SOUND_REQ is masked; MSHvSF keeps it
    unmasked, so core 1 waits for the whole sound frame at every frame start. With key scsppos=1 such a frame overlaps
    too, and three things keep what the SH-2s see as Kronos has it (the sound frame first, then the CPU frame) except one:
      - SH-2 writes to sound RAM (and to MCIRE) go to a write log while the sound frame runs; the sync applies them in
        order after the sound frame: Kronos's order (exact);
      - SH-2 reads of sound RAM are answered at once when the 16-byte granule was never written by the sound side
        (68000, SCSP DMA, SCSP DSP: kr_sp_ever, sticky) and holds no logged write; else they sync. Exact unless the sound
        side writes such a granule for the first time in the frame of the read (counted: kr_sp_st.miss);
      - INEXACT: a SOUND_REQ the sound frame raises at sample s reaches the SCU at the first deciline d with
        s <= d * nsamp / ndec (kr_sp_due), where the 68000 raised it, instead of before the frame's first line. Core 1
        waits at a deciline until the sound thread has passed it, so the result depends on emulated positions only.
    Requests stay positional after a mid-frame sync, so the result does not depend on where syncs happen.
    Key scsppos (kr_scsp_pos): 0 off (default), 1 the above, 2 test: write log and clean reads in P1 frames (requests
    as P1: hashes must equal 0), 3 test: positional requests without the overlap (the sound frame first, as Kronos:
    hashes must equal 1 on every game; 3 against 0 is the inexact part alone).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#ifndef KRSNDPOS_H
#define KRSNDPOS_H

#include <stdint.h>	/* plain types (= the core's u8 / u32 / u64): the bench includes this without the core's headers */

struct SH2_struct_s;

enum { KR_SP_OFF, KR_SP_ON, KR_SP_P1ACC, KR_SP_NOOVL };
extern int kr_scsp_pos;			/* the key */

/* this frame (set by core 1 at the frame start, before the sound thread gets its cycles) */
extern volatile int kr_sp_req_on;	/* SOUND_REQs of the sound frame are delivered at their positions */
extern int kr_sp_acc_on;		/* while overlapped: write log and clean reads */
#define KR_SP_END 0xFFFFFFFFu
extern volatile uint32_t kr_sp_done;		/* sound thread: 256-cycle steps done in this sound frame, KR_SP_END at its end */

/* granules (16 bytes of sound RAM) the sound side ever wrote, both aliases (mem4b 0 mirrors every 128 KB) */
#define KR_SP_GRAN 32768u
extern uint8_t kr_sp_ever[KR_SP_GRAN / 8];
extern unsigned kr_sp_first;		/* sound thread: granules tagged for the first time */

typedef struct {
	unsigned frames, ovl;		/* frames with positional requests; of them overlapped */
	unsigned reqs, leftover, overflow;	/* delivered at their positions, at the frame end, not held (queue full) */
	unsigned long long delay;	/* sum over delivered requests of their deciline (the delay against line 0) */
	unsigned posw;			/* decilines where core 1 waited for the sound thread */
	unsigned long long posw_spins;
	unsigned clean, waitr;		/* reads answered at once / that synced */
	unsigned logged, reglog, logmax, logfull;	/* writes logged (of them MCIRE), most in a frame, log full */
	unsigned syncs;			/* mid-frame syncs in frames with the log */
	unsigned miss;			/* early reads of a granule the sound side then wrote first in that frame */
	unsigned reqsite;		/* SCU request sites passed without a wait in positional frames */
	unsigned allframes, first60;	/* frame starts; kr_sp_first at the 60th (first tags after it: the miss risk) */
} kr_sp_stats_t;
extern kr_sp_stats_t kr_sp_st;

/* a logged write; kind: RAM byte / word / long, register byte / word */
enum { KR_SPW_B, KR_SPW_W, KR_SPW_L, KR_SPW_RB, KR_SPW_RW };
typedef struct {
	uint32_t a, v;
	struct SH2_struct_s *c;
	uint8_t *m;
	uint8_t kind;
} kr_sp_ent;
#define KR_SP_LOG_MAX 2048
#define KR_SP_REQ_MAX 64
#define KR_SP_RD_MAX 1024

/* what the module calls outside it: the core's functions (scsp_pos.c), a unit case's models */
typedef struct {
	void (*deliver)(void);			/* ScuSendSoundRequest */
	void (*apply)(const kr_sp_ent *e);	/* the logged write, to the sound side */
	void (*idle)(unsigned spins);		/* core 1 waits for the sound thread (spin, yield, sleep) */
} kr_sp_ops_t;
extern kr_sp_ops_t kr_sp_ops;

/* ---- core 1 ---- */
/* frame start (scsp.c ScspFrameStart, before its P1 test): sets this frame's mode; 1: overlap it (B9b-2) */
int kr_sp_frame_start(int deferrable, uint64_t cycles, int carry);
/* a deciline d of ndec is about to run: deliver the requests due by it (waits for the sound thread if needed) */
void kr_sp_pos(uint32_t d, uint32_t ndec);
/* after the frame's end sync: requests not delivered yet, then the frame's mode off */
void kr_sp_frame_end(void);
/* an SH-2 side read of sound RAM while overlapped: 1 = may read now (counted), 0 = sync first */
int kr_sp_read(uint32_t a, int size);
/* an SH-2 side write while overlapped: 1 = logged, 0 = sync first */
int kr_sp_write(struct SH2_struct_s *c, uint8_t *m, int kind, uint32_t a, uint32_t v);
/* the sound frame is done (ScspSyncFrameSlow; at_end: the frame end sync): count misses, apply the log */
void kr_sp_synced(int at_end);
/* a run starts (bench): counters, the ever bitmap */
void kr_sp_reset_run(void);

/* ---- sound thread ---- */
/* a SOUND_REQ from the sound side (scsp.c scu_interrupt_handler): 1 = held for its position */
int kr_sp_sound_req(void);
/* one 256-cycle step (68000 + SCSP) done / the sound frame done (before its post) */
void kr_sp_sample_done(void);
void kr_sp_frame_done(void);
/* the sound side wrote sound RAM at a (68000, SCSP DMA, SCSP DSP) */
static inline void kr_sp_tag(uint32_t a)
{
	const uint32_t g = (a & 0x7FFFF) >> 4, h = (a & 0x1FFFF) >> 4;
	if (!(kr_sp_ever[g >> 3] & (1u << (g & 7)))) {
		kr_sp_ever[g >> 3] |= (uint8_t)(1u << (g & 7));
		kr_sp_first++;
	}
	kr_sp_ever[h >> 3] |= (uint8_t)(1u << (h & 7));
}

/* positions: the last sample due by deciline d; the deciline a request of sample s is due at */
static inline uint32_t kr_sp_smax(uint32_t d, uint32_t nsamp, uint32_t ndec) { return (uint32_t)(((uint64_t)d * nsamp) / ndec); }
static inline uint32_t kr_sp_due(uint32_t s, uint32_t nsamp, uint32_t ndec) { return (uint32_t)(((uint64_t)s * ndec + nsamp - 1) / nsamp); }

#endif
