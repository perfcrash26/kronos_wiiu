/*  Wii U port of Kronos: the span scheduler (krsched.c).

    Kronos runs both SH-2s and the SCU in 32-cycle steps, the master first ("lockstep"). The span scheduler runs
    them in larger quanta of kr_sched_q cycles over spans of decilines without a VDP event, and keeps what one CPU
    must see of the other at the right time:
      - a master quantum ends early ("cut") at an input-capture write to the slave (the slave takes it at the
        master's time of the write), at a write to an SMPC / CD block / VDP / SCU register whose effect is seen at
        once, and at a store into a Work RAM page the slave watches;
      - a CPU watches the Work RAM pages its busy-wait loops poll (krloop.c) and per-game seed pages;
      - master stores into pages the slave watches are logged; the slave then runs in pieces up to each store's
        time (the store undone before, redone at its time);
      - quanta end where an active SCU DMA transfer does.
    kr_sched 0: the lockstep as upstream. 1: spans in quanta cut at every deciline end, no other cuts (at q 32 it is
    the lockstep exactly: a check of the plumbing). 2: the scheduler above. The player picks the per-game
    settings with kr_sched_game ("Timing: Fast").

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#ifndef KRSCHED_H
#define KRSCHED_H

#include <stdint.h>

struct SH2_struct_s;
struct krblk;

/* ---- switches (set by the frontend before a run) ---- */
extern int kr_sched;        /* 0 lockstep, 1 spans cut at decilines, 2 the span scheduler */
extern int kr_sched_q;      /* the quantum in cycles */
extern int kr_hot_w;        /* without the store log: cycles of 32-cycle quanta after a cut on a watched store */
extern int kr_watch_poll;   /* 0: no pages from busy-wait loops (seed pages only) */
extern int kr_watch_once;   /* 1: a loop marks its pages once per loop address, not again when rebuilt after a flush */
extern int kr_regcut;       /* 0: every register write cuts; 1: only those whose effect is seen at once */
extern int kr_wlog;         /* 1: log master stores into slave-watched pages instead of cutting */
extern int kr_wlog_g;       /* logged stores closer than this to the slave's last stop are redone without a piece */
extern int kr_dma_ev;       /* 1: quanta end where an active SCU DMA transfer ends instead of running at 32 */

/* ---- the running quantum (yabause.c / krblk.c / memory.c / sh2core.c) ---- */
extern int kr_cut_armed;    /* the master runs a quantum kr_cut may end (2: also on a watched store; 1: 32 cycles) */
extern int kr_cut_cause;    /* the first cut's cause in this quantum (KR_CUT_*), 0 none */
extern int kr_hot_left;     /* cycles left in the window of 32-cycle quanta */
extern int kr_ic_defer;     /* a master input-capture write to the slave waits for the slave's time */
extern uint32_t kr_ic_at;   /* the master's cycles at that write, from kr_m_c0 (its cycles at the quantum start) */
extern uint32_t kr_m_c0;
enum { KR_CUT_NONE, KR_CUT_IC, KR_CUT_REG, KR_CUT_WATCH, KR_CUT_N };

/* the store log */
typedef struct { uint32_t addr, t; uint8_t size, low, oldb[4], newb[4]; } kr_wl_ent;
#define KR_WL_MAX 128
extern kr_wl_ent kr_wl[KR_WL_MAX];
extern int kr_wl_n;

/* end the running master's quantum after more cycles (0: after this instruction) */
void kr_cut(struct SH2_struct_s *sh, int cause, uint32_t after);
/* memory.c, around a CPU write through C (kr_sched 2): kr_before_write returns 1 when the store is logged
   (kr_after_write completes the entry); kr_after_write cuts on watched pages and registers */
int kr_before_write(struct SH2_struct_s *sh, uint32_t addr, int size);
void kr_after_write(struct SH2_struct_s *sh, uint32_t addr, int logged);
/* undo all logged stores (newest first); redo entry i (a notify when its page holds code now) */
void kr_wl_undo(void);
void kr_wl_redo(int i);

/* ---- watched pages ---- */
extern uint32_t krblk_watch_n[2];   /* pages marked per CPU */
/* CPU cpu (0 master, 1 slave) watches the Work RAM page of addr */
void krblk_watch_page(int cpu, uint32_t addr);
/* krblk.c: block b runs for the first time through the dispatcher: mark the pages it polls when it is a loop */
void krsched_watch_loop(struct SH2_struct_s *sh, struct krblk *b);
/* krblk.c, at the core's start (the page tags are cleared there): no watched pages, no loops seen */
void krsched_reset(void);

/* ---- per-game settings by product code ----
   kr_sched_game: kr_sched 2 with quantum q (0: the table's), the game's seed pages, kr_watch_once 1 and kr_regcut,
   kr_wlog, kr_dma_ev set to m2a; returns the quantum, 0 for a game not in the table (nothing changed).
   kr_sched_auto: the same with q 0 and m2a 1. kr_sched_game_name: the table's product code or NULL.
   kr_sched_reseed: the watched pages back to the game's seeds alone (after a state load, as a fresh start has them) */
int kr_sched_game(const char *product_code, int q, int m2a);
int kr_sched_auto(const char *product_code);
const char *kr_sched_game_name(const char *product_code);
void kr_sched_reseed(void);

/* ---- the frame loop (yabause.c) ----
   What yabause.c's deciline loop lends the scheduler: its cycle table, its line-event steps and its CPU step. */
typedef struct
{
   const uint32_t (*cycles)[2][2];   /* [deciline][0 CPUs, 1 SMPC / CD block][PAL 0, NTSC 1] */
   int steps;                        /* decilines per line */
   int min_step;                     /* the lockstep's step (32) */
   int hblank_out, hblank_in_it, hblank_in, vblank_in_it, vblank_in, vblank_out_it, vblank_out;
   void (*exec_sync)(struct SH2_struct_s *sh, int cycles);   /* run one CPU, carrying its overshoot */
} krsched_frame;
/* run from the current deciline to the end of the span (kr_sched 1 or 2), then the deciline count is past it */
void krsched_span(const krsched_frame *f);

#endif
