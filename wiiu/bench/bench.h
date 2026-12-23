/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: what its files share. The keys are listed in kronos_bench.c.
 *   bench_sys.c       fixed clock and rand(), the log
 *   bench_opts.c      the settings (cfg): defaults, config.txt and key=value parsing, the core options
 *   bench_frontend.c  the libretro callbacks, the audio hash and the memory hashes (run)
 *   bench_stats.c     frame-time statistics: STATS and LEDGER lines
 *   bench_replay.c    replay= / record=: input logs and the scene lines
 *   bench_state.c     save states, their .cart and .ext files
 *   kronos_bench.c    a run (run_game), the run list, main
 */
#ifndef BENCH_H
#define BENCH_H

#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include "libretro.h"

#ifdef __WIIU__
#ifndef BENCH_DIR_DEFAULT   /* a build can set its own folder: make ... BENCH_DIR=<name under sd:/wiiu> */
#define BENCH_DIR_DEFAULT "fs:/vol/external01/wiiu/kronos_bench"
#endif
#else
#define BENCH_DIR_DEFAULT "bench"
#endif

#ifndef BENCH_BUILD
#define BENCH_BUILD "dev"
#endif

#define MAX_OPTS 32
#define MAX_PRESS 64
#define MAX_TIMES 4096

/* ---- bench_opts.c: the settings of the current run (defaults, then config.txt, then the run's keys) ---- */
typedef struct {
    char bench_dir[400];
    char game[200], label[64];
    int frames, hash_every, stat_every;
    int audio_on, pace_on, auto_exit, hold_s, fresh_save;
    int mem_hash;
    int present_on, shot_every, shot_from, gpu_ts, ledger_on;
    int probe_on;	/* probe=0|1 */
    int census_on, census_from;	/* census=0|1 censusfrom=<frame> (krcensus.h) */
    int hot_on;	/* hot=0|1: block hotness counters (wiiu/sh2_ppc/krhot.h), HOT lines + <dir>/hot_<label>.txt */
    int replay_n, replay_at;	/* jitreplay=<n> jitreplayat=<frame>: warm/cold replay of the n hottest blocks (wiiu/measure/krreplay.h) */
    char lockstep[200];	/* lockstep=w:<file> / W:<file> (links on) / r:<file>: H6 (wiiu/measure/krlock.h), KRLOCK lines */
    char play[200];	/* play=w:<file>: H16, what reaches the SH-2s from outside (wiiu/measure/krplay.h), KRPLAY line */
    char prog[200];	/* prog=<image>, with play=: an own SH-2 program instead of the game (wiiu/measure/krprog.h) */
    int flow_on;	/* flow=1: control flow at block ends, cores 10/11 (wiiu/measure/krflow.h), FLOW lines */
    int jdump_on;	/* jitdump=1 (x86 simulator, with probe=1): every compiled block's words and counts to <dir>/jit_<label>.txt */
    int prof_on, prof_mark;	/* prof=0|1 profmark=0|1 (krprof.h) */
    int gap_on;	/* gap=0|1: Wii U thread census per run, gap_<label>.txt (bench_prof.c) */
    int sched_mode, sched_q, hot_w, w_poll;	/* sched=0|1|2 q=<n> hotw=<n> (krsched.h) */
    /* wonce= regcut= wlog= wlogg= dmaev= (m2a=1: 1 1 1 32 1); gsched=1: the per-game table (krsched.c) */
    int w_once, reg_cut, w_log, w_log_g, dma_ev, g_sched;
    /* timing=fast|accurate|exact: the player's Timing setting (fast: gsched=2, the table's q 512; accurate: gsched=2
       q=64; exact: sched=0); gsched=2: the table with wonce only (the player's switches), q= when given, else the
       table's; a game not in the table gets sched=2 wonce=1 with that q (512 by default) and no seeds. A scene's
       "timing" line applies when the run sets none of sched= gsched= timing= itself. */
    int timing_mode, q_set, sched_keys;
    char watch_list[1024];	/* watch=m<hex>,s<hex>,...: seed pages a CPU watches */
    int gx_inv;	/* gxinv=<n>: the renderer's debug switches (wiiu/video/gxr_gpu.h gxr_dbg_set) */
    int pres_mode;	/* pres=0|1|2: frame pacing (wiiu/video/gxr_present.h: block, replace, drop) */
    int tv_size;	/* tv=0..3: TV picture size (gxcore gxc_present_set_tv: auto, 1080p, 720p, 480p) */
    int scu_idle_on;	/* scuidle=0|1: the SCU DSP idle-loop skip (exact fast path) */
    int scu_dsp;	/* scudsp=0|1: the SCU DSP's fast run (exact; default 1) */
    int scsp_sync_on;	/* scspsync=0|1: wait for the sound frame at the first sound access */
    int scsp_req_on;	/* scspreq=0|1: the SCU sound-request sites wait only if the sound frame can raise one */
    int scsp_pos;	/* scsppos=0..3: B9b-2, the sound frame beside a frame with SOUND_REQ unmasked (krsndpos.h; default 0) */
    int shot_ppm;
    int save_at, state_check, save_reload;	/* savereload=1: load the saved state back at once */
    int memdump_at;
    unsigned memdump_addr, memdump_len;
    char memdump_name[64];
    char audio_dump[64];
    char save_name[64], load_name[64];
    int sampler_hz, spinners_on, watchdog_on, prof_start;
    int why_from;	/* why=<frame>: F5, why each block is compiled (krwhy.h), from that frame; -1 off */
    int runs_per_launch;	/* runsperlaunch=N (config.txt), see the key list */
    struct { int frame, id, len; } press[MAX_PRESS];
    int n_press;
    char replay_name[64], record_name[64];	/* replay=<name> / record=<name>: input logs (format in the key list) */
    int jit_pool;	/* jitpool=<blocks>: block pool size for this launch (0: the core's default) */
    int wn_filter;	/* wnfilter=0|1 */
    int dma_fast;	/* dmafast=0|1 (wiiu/core/scu_dma.c) */
    int jit_evict;	/* jitevict=0|1 */
    int jit_bus, jit_loop;	/* jitbus=0|1 (C reads that leave the bus flag clear end no block run), jitloop=0|1 (closed-form count loops) */
    int f4l;		/* f4l=0|1: closed form of poll loops (krppc_poll_loops, F4L) */
    int jit_jc;	/* jitjc=0|1 (the jump cache: jumps through a register look their target up in generated code) */
    int jit_mac, jit_reuse;	/* jitmac=0|1, jitreuse=0|1 (A/B of the two) */
    int f5;	/* f5=0|1: F5, a discarded compiled block taken back when its words are the same (krblk.h krblk_revive); default 1 */
    int jit_selftest;	/* jitselftest=1: run it after the first frame (a JITSELFTEST line; it flushes the recompiler) */
    int cpu_every;	/* cpuevery=<n>: a CPU line (both SH-2s, CD block registers) every n frames */
    int shaders_text;	/* shsrc=0|1 (config.txt, per launch): compile the GLSL text, not the offline .gsh (diag builds) */
    int bmp_ls;	/* bmpls=0|1: GX2 renderer, bitmap line scroll read on linearly past the row end (default 1; 0 = the old wrap) */
    time_t fixed_time;	/* time=<epoch seconds> */
} bench_cfg;
extern bench_cfg cfg;
extern const char *const timing_names[3];
int timing_parse(const char *v);
void set_opt(const char *k, const char *v);	/* a core option (kronos_<name>) */
const char *get_opt(const char *k);
void opts_log(void);	/* an "opt" line per core option */
void set_key(char *line);	/* one key=value */
void read_config(void);	/* <dir>/config.txt */
void defaults(void);

/* ---- bench_frontend.c: the libretro side and what a run measures ---- */
typedef struct {
    char sys_dir[500], save_dir[500];
    enum retro_pixel_format pixfmt;
    int frame_no;	/* the frame being run (0-based; -1 while loading) */
    uint32_t ahash, msum;	/* chained audio hash, chained memory hashes */
    unsigned dupes, pictures;
    uint64_t audio_frames;
    FILE *audio_file;	/* audiodump= */
    uint64_t total_us;	/* frame times (bench_stats.c) */
    uint32_t worst_us;
    int worst_frame;
} bench_run;
extern bench_run run;
void frontend_install(void);	/* the callbacks, before retro_init */
int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id);
uint32_t hash_bytes(const uint8_t *p, size_t n);
void mem_hashes(uint32_t h[6]);	/* hwram lwram sndram vdp1ram vdp2ram cram */
void mem_hash_log(void);	/* a MEM line, folded into msum */

/* ---- bench_sys.c ---- */
uint64_t now_us(void);
void clock_start(void);	/* the log's time 0 */
void rand_reset(void);	/* rand() as from a fresh start */
void blog(const char *fmt, ...);
void core_log(enum retro_log_level level, const char *fmt, ...);

/* ---- bench_stats.c ---- */
void stats_reset(void);
void stats_add(int frame, uint64_t us);	/* a frame's time */
int stats_full(void);	/* the window holds MAX_TIMES frames */
void stats_emit(double fps);	/* STATS (and LEDGER) for the window, which starts again */

/* ---- bench_replay.c ---- */
int replay_load(void);	/* cfg.replay_name; 0: not loaded */
void replay_options(void);	/* the scene's options and timing, before the game loads */
void replay_after_load(void);	/* the BIOS the scene was recorded with */
int replay_pads(void);
void replay_start(int on);	/* the frame loop starts: replaying (on) or not; the record starts empty */
int replay_on(void);
unsigned replay_mask(unsigned port);
int replay_checks(void);	/* the scene's check lines */
void inp_frame(int f);	/* before frame f (1-based) runs */
void replay_check(int f, const uint32_t *h);	/* after frame f: its MEM hashes */
void replay_check_frame(int f);	/* after frame f: a check frame hashevery does not reach */
void replay_end(const char *label);	/* REPLAY_RESULT, replaying ends */
void record_write(int n_frames);

/* ---- bench_state.c ---- */
void state_save(void);
void state_roundtrip(void);
int state_load_full(void);	/* cfg.load_name with its .cart and .ext */

/* the bus as the DMA sees it (sys/memory/src/memory.c): no SH-2 context, no cache, no access timing */
extern uint8_t DMAMappedMemoryReadByte(uint32_t addr);
extern void DMAMappedMemoryWriteByte(uint32_t addr, uint8_t val);

#endif
