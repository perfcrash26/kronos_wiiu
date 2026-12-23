/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: headless libretro frontend for the Kronos core, Wii U (wut) and Linux (the x86 reference).
 *
 * Runs one game for N frames with the core linked in statically and logs, tagged "[kronos ...]":
 *   FRAME  f=<n> ahash=<chained audio> msum=<chained memory hashes>      every hashevery frames
 *   MEM    f=<n> hwram lwram sndram vdp1ram vdp2ram cram                 every hashevery frames (memhash=1)
 *   STATS  window frame times (mean / median / p99 / max ms) and percent of full speed
 *   RESULT one line at the end
 * The hashes are taken over sample values and over memory as the Saturn sees it (bytes for memory kept in Saturn
 * byte order, 16-bit values for memory kept as host-order words), so a big-endian and a little-endian build agree.
 * ahash is the reference runner's hash of the audio stream, so the numbers compare with it.
 * The core is built without a renderer (NULLVID) for now: every frame comes as a repeat, there is no picture.
 *
 * Settings: <dir>/config.txt, one key=value per line; the Linux build also takes them after the directory:
 *   kronos_bench <dir> game=nights.cue frames=3000
 * Keys: time=<epoch s> game label frames hashevery statevery audio pace autoexit hold freshsave memhash
 *       sampler=<Hz> spinners=1 watchdog=0|1 profstart=<frame>   (Wii U: PC sampler, per-core load, stall report)
 *       press=<frame>:<button>:<frames>   (several allowed)
 *       memdump=<frame>:<hex address>:<hex bytes>:<file>   (bus reads, to <dir>/shots)
 *       audiodump=<file>   (<dir>/shots, s16le stereo)
 *       savestate=<frame>:<name> statecheck=1 savereload=1 loadstate=<name>   (<dir>/states; savereload: the saved
 *       state is loaded back at once, as the player does when a scene starts; a state is only good for the host
 *       byte order that wrote it: make Wii U states in Cemu). The core's states do not hold an extended RAM
 *       cartridge's memory: with kronos_addon_cartridge=1M_extended_ram or 4M_extended_ram it is written beside the
 *       state as <name>.cart (bytes as the bus reads them, so one file serves both hosts) and read back after
 *       loadstate when that file exists. Likewise <name>.ext (wiiu/common/state_ext.h: the frame count, backup RAM
 *       and the sound side's CD audio ring, which states leave out; without it a loaded run drifts from the run
 *       that saved): written by savestate and the player's scenes, used by loadstate when it exists.
 *       replay=<name> record=<name>   (<dir>/states, Wii U also fs:/vol/content/states): an input log (format
 *       below) that drives Saturn pads 1 and 2 frame by frame (replay; the press= keys and the Wii U pads are then
 *       not read), or the pads the run gives the core written as one (record). With loadstate, frame 1 is the
 *       first frame after the state. The player's "Record scene" makes a state and a log: loadstate=<n>.state
 *       replay=<n>.inp frames=<frames from its .txt>.
 *     Input log (.inp, text): "# ..." comments, then "<frame> <port> <mask>" lines in frame order (port 0 or 1,
 *     mask in hex: the libretro joypad bits, 1 << RETRO_DEVICE_ID_JOYPAD_*), each mask held from that frame until
 *     the port's next line, and a last line "end <frames>": the frames recorded (after it, no buttons). A line
 *     "pads <n>" before them: Saturn pads connected (the player: 2; the bench: 1, its default; a second pad is a
 *     peripheral the game sees, so replay connects it only for pads 2). The player's scenes also carry
 *     "opt kronos_<option>=<v>" (the core options it ran with, used unless the run sets that key itself),
 *     "bios <fnv>" (an ERROR line if this BIOS differs), and "check <frame> <hwram> <lwram> <sndram>
 *     <vdp1ram> <vdp2ram> <cram>" (MEM hashes after that frame: REPLAY lines say where the replay left the
 *     recording, and REPLAY_RESULT sums it up).
 *       kronos_<option>=<value>          (core options, yabause/src/libretro/libretro_core_options.h)
 *       gpu_ts=0|1   (GX2: GPU timestamps per composed frame, a GPU line per report: ms per stage, GPU busy)
 *       pres=0|1|2   (GX2 renderer: frame pacing, wiiu/video/gxr_present.h: 0 blocking present, 1 never wait + replace,
 *                     2 never wait + no compose while a flip is pending; a "GXR ... present" line per report)
 *       tv=0|1|2|3   (GX2 renderer: TV picture size, gxcore gxc_present_set_tv: 0 auto = WHBGfx's, 1 1080p, 2 720p,
 *                     3 854x480 = one picture for TV and GamePad; tv= in the "GXR ... present" line)
 *       shsrc=1      (config.txt: the renderer compiles its GLSL text instead of loading the offline .gsh; diag builds)
 *       bmpls=0|1   (GX2 renderer: a bitmap with line scroll is read on linearly past the end of a row, as Kronos-GL; 0 =
 *                    the old wrap in the row, NiGHTS intro lines; default 1)
 *       ledger=0|1   (the core's emulation-thread time ledger, wiiu/measure/krledger.h: a LEDGER line per STATS line)
 *       census=0|1 censusfrom=<f>   (GX2: the graphics census, wiiu/measure/krcensus.h: "census" + "CENSUS" lines at
 *                    the end of the run, means per frame from frame censusfrom (default 60); counts only)
 *       probe=0|1    (the event counters, wiiu/measure/krprobe.h: PROBE lines at the end of the run; exact on
 *                    x86 with kronos_sh2core=10, the recompiler's cost per block / kind with 12 on x86)
 *       prof=0|1 profmark=0|1   (guest profiler, wiiu/measure/krprof.h: from frame profstart to the end, with
 *                    sampler=<Hz> on the Wii U; PROF lines to <dir>/prof_<label>.txt, PROF summary lines. profmark=1: also
 *                    a block marker in generated code, for a sampler without the interrupted PC: Cemu)
 *       hot=0|1      (block hotness, wiiu/sh2_ppc/krhot.h: an entry counter in every compiled block, exact counts and edges
 *                    with kronos_sh2core=10; from profstart to the end, HOT lines and <dir>/hot_<label>.txt)
 *       why=<frame>   (wiiu/measure/krwhy.h, F5: the cause of each compile from that frame on, KRWHY lines)
 *       f5=0|1      (F5, wiiu/sh2_ppc/krblk.h krblk_revive: a discarded compiled block whose words are the same again is taken
 *                    back without a compile; SH2F5 line; default 1)
 *       play=w:<file>   (wiiu/measure/krplay.h: everything that reaches the SH-2s from outside, from the first frame on, for the
 *                    unit suite to replay: a KRPLAY line; not the cache emulation, no state load meanwhile)
 *       prog=<image>   (wiiu/measure/krprog.h, with play=: one of the unit suite's own SH-2 programs from the first slice on, in
 *                    cleared Work RAM; no instruction of the BIOS or the game runs: wiiu/tools/krppc-play-record.sh)
 *       jitreplay=<n> jitreplayat=<frame>   (wiiu/measure/krreplay.h, implies hot=1: the n hottest blocks are picked at
 *                    jitreplayat (default frames - 60), captured at their next entry, and replayed alone after the
 *                    RESULT line, warm and with the caches emptied: REPLAY lines)
 *       gap=0|1      (Wii U: thread census per run, run time per thread and core, to <dir>/gap_<label>.txt; with
 *                    sampler=<Hz> also the core-1 samples outside the emulation thread, wiiu/bench/bench_prof.c)
 *       scspreq=0|1  (the SCU sound-request sites wait for the sound frame only if it can raise one; default 1)
 *       scsppos=0|1|2|3  (B9b-2, wiiu/include/krsndpos.h: 1 the sound frame beside frames with SOUND_REQ unmasked, its
 *                    requests delivered at their own positions (not exact); 2 test: write log + clean reads in P1 frames
 *                    (hashes = 0); 3 test: positional requests without the overlap (hashes = 1); SCSPPOS line; default 0)
 *       axcore=0|1|2 (Wii U: the core AX is initialised on, its frame thread runs there; default 0)
 *       scudsp=0|1   (the SCU DSP's fast run, scu.c ScuDspExecFast: same effects, the idle loop in closed form from any
 *                    point; default 1)
 *       present=0|1 shotevery=<n> shotfrom=<f> shotppm=0|1   (GX2 renderer cores, wiiu/video/gxr.h: present=1 composes and shows
 *       the picture; every nth frame's picture is hashed into a PICTURE line, and with shotppm=1 (default on x86)
 *       written to <dir>/shots/<label>_f<NNNNN>.ppm as the reference runner names them. VREC/GXR lines
 *       (recorded stream: events, bytes, recording cost, ring high-water) come with every FRAME line.)
 * Several runs: <dir>/runs.txt (on the Wii U also fs:/vol/content/runs.txt, bundled in the .wuhb), one run per
 * line: "<label> key=value key=value ...". Every run starts from the defaults plus config.txt. Before a run
 * starts, the number of the next one is written to <dir>/progress.txt, so after a crash or freeze the next launch
 * continues behind the run that failed. Kronos does not start a second game in one process the way it starts the
 * first (some BIOS work RAM differs), so by default one run goes per launch
 * (runsperlaunch=1 in config.txt): the app then ends with BATTERY_NEXT and relaunches itself (SYSRelaunchTitle) for
 * the next run, so one tap on the tile runs the whole list; <dir>/norelaunch: back to the menu instead.
 * Layout: <dir>/games, <dir>/system (BIOS: system/kronos/saturn_bios.bin), <dir>/saves, <dir>/shots.
 * Files: bench.h lists the parts; this one runs a game (run_game) and the run list (main).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "bench.h"
#include "krfast.h"	/* the fast paths' switches (scuidle=, dmafast=, scspsync=, scspreq=) */
#include "krsndpos.h"	/* B9b-2: scsppos= and its counters */
#include "krledger.h"	/* the core's emulation-thread ledger (ledger=1) */
#include "krprobe.h"	/* the event counters (probe=1) */
#include "krcensus.h"	/* the graphics census (census=1) */
#include "krsched.h"	/* the span scheduler (sched=, q=, timing=) */
#include "krprof.h"	/* guest profiler (prof=1) */

#ifdef __WIIU__
#include <whb/proc.h>
#include "log_wiiu.h"
#include "bench_wiiu.h"
#include "codegen_wiiu.h"
#endif

extern char *Cs2GetCurrentGmaecode(void);
/* the disc header's product number (yabause/src/utils gameinfo.c, read before the load): the CD block has none
   before a boot's first frame, so a boot run's gsched= / timing= looks the game up by this, as the player does */
typedef struct {
    char system[17], company[17], itemnum[11], version[7], date[11], cdinfo[9], region[11], peripheral[17], gamename[113];
} bench_game_info;
extern int GameInfoFromPath(const char *filename, bench_game_info *info);
static char disc_product[12];
static int relaunch_next;	/* runs left after this launch: SYSRelaunchTitle instead of the Wii U Menu */

/* the SH-2 block cache core (wiiu/sh2_ppc/krblk.c) counts what it does; weak: a core without it has none */
extern uint32_t krblk_stats[8] __attribute__((weak));
extern int krblk_revive __attribute__((weak));	/* krblk.c: F5, bench f5= */
extern uint32_t krblk_revived[2] __attribute__((weak)), krblk_revive_miss __attribute__((weak));
extern unsigned krblk_pool_blocks __attribute__((weak));
extern int krppc_native_mac __attribute__((weak));	/* krppc.c: mac.l / mac.w as PowerPC code (1) or by their handlers */
extern int krblk_pool_reuse __attribute__((weak));	/* krblk.c: reuse the slots of discarded blocks before a pool flush */
extern int kr_wn_filter __attribute__((weak));	/* krblk.c: write-notify filter */
extern int krblk_pool_evict __attribute__((weak));	/* krblk.c: evict a window of live blocks before a pool flush */
extern int krppc_bus_fix __attribute__((weak)), krppc_count_loops __attribute__((weak));	/* krppc.c: bus-flag and count-loop switches */
extern int krppc_selftest(char *msg, unsigned size) __attribute__((weak));	/* krppc_selftest.c: the mac.l / mac.w self-test */
extern void krl_cpu_line(char *buf, unsigned size) __attribute__((weak));
extern uint64_t krppc_stats[16] __attribute__((weak));
extern int krppc_jump_cache __attribute__((weak));	/* krppc.c */
extern int krppc_poll_loops __attribute__((weak));	/* krppc_branch.c: F4L */
extern uint32_t krppc_poll_closed __attribute__((weak)), krppc_poll_limited __attribute__((weak));
extern uint32_t krppc_poll_sum[2] __attribute__((weak));	/* F4L: the turns and cycles the closed forms skipped */
extern uint64_t krppc_sim_count[4] __attribute__((weak));
extern uint64_t krppc_sim_cat[8] __attribute__((weak));
extern uint64_t krppc_sim_calls[8] __attribute__((weak));
/* the GX2 renderer's render thread (wiiu/video/gxr.h); weak: a NULLVID core has none */
extern void gxr_bench_options(int present, int shot_every, const char *shot_dir, const char *label) __attribute__((weak));
extern void gxr_bench_shot_from(int frame) __attribute__((weak));
extern void gxr_bench_gpu_ts(int on) __attribute__((weak));
extern void gxr_bench_gx_invalidate(int mode) __attribute__((weak));
extern void gxr_bench_present_mode(int mode) __attribute__((weak));
extern void gxr_bench_present_tv(int tv) __attribute__((weak));
extern void gxr_bench_shaders_from_text(int on) __attribute__((weak));
extern void gxr_bench_bitmap_ls(int on) __attribute__((weak));
extern void gxr_bench_frame(uint32_t frame) __attribute__((weak));
/* block hotness (wiiu/sh2_ppc/krhot.h) and the warm/cold block replay (wiiu/measure/krreplay.h); weak: a core without them */
extern int krhot_on __attribute__((weak));
extern void krhot_begin(void) __attribute__((weak));
extern void krhot_report(const char *label, unsigned frames, void (*line)(const char *)) __attribute__((weak));
extern void krhot_dump(FILE *f, const char *label, unsigned frames) __attribute__((weak));
extern int krreplay_arm(int n) __attribute__((weak));
extern void krreplay_run(const char *label, void (*line)(const char *)) __attribute__((weak));
/* recompiler measurement: control flow at block ends (wiiu/measure/krflow.h), the simulator's word dump
   (wiiu/sh2_ppc/krppc_host_sim.c); weak: a core without them */
extern int krlock_open(const char *path, int write, int links) __attribute__((weak));	/* H6 lockstep (krlock.h) */
extern int krplay_open(const char *path) __attribute__((weak));	/* H16 record (krplay.h) */
extern int krplay_report(const char *label, void (*line)(const char *)) __attribute__((weak));
extern int krplay_nobios __attribute__((weak));
extern int krplay_prog(const char *path) __attribute__((weak));	/* own program (krprog.h) */
extern int krblk_why_start(int from) __attribute__((weak));	/* F5: why blocks are compiled (krwhy.h) */
extern void krwhy_frame(void) __attribute__((weak));
extern void krwhy_report(const char *label, void (*line)(const char *)) __attribute__((weak));
extern int krwhy_on __attribute__((weak));
extern int krlock_report(const char *label, void (*line)(const char *)) __attribute__((weak));
extern int krflow_on __attribute__((weak));
extern void krflow_begin(void) __attribute__((weak));
extern void krflow_report(const char *label, unsigned frames, void (*line)(const char *)) __attribute__((weak));
extern int krppc_jdump_on __attribute__((weak));
extern void krppc_jdump(FILE *f, const char *label, unsigned frames) __attribute__((weak));
extern void gxr_bench_report(const char *label, int frame) __attribute__((weak));
extern void gxr_set_log(void (*fn)(const char *line)) __attribute__((weak));
extern void gxr_drain(void) __attribute__((weak));
extern void gxr_final_shutdown(void) __attribute__((weak));
static void gxr_line(const char *l) { blog("%s", l); }
static void probe_line(const char *l) { blog("%s", l); }
static void sh2blk_report(const char *name)
{
    if (&krblk_stats[0] != NULL)
        blog("SH2BLK %s built=%u discarded=%u touch_hits=%u flushes=%u runs=%u table_calls=%u stopped=%u pc_mismatch=%u", name,
             krblk_stats[0], krblk_stats[1], krblk_stats[2], krblk_stats[3], krblk_stats[4], krblk_stats[5], krblk_stats[6],
             krblk_stats[7]);
    if (&krblk_revive != NULL && krblk_revive)
        blog("SH2F5 %s revived=%u/%u revive_miss=%u", name, krblk_revived[0], krblk_revived[1], krblk_revive_miss);
    if (&krppc_poll_loops != NULL && &krppc_poll_sum[0] != NULL)
        blog("SH2F4L %s f4l=%d closed=%u limited=%u skipped_turns=%u skipped_cycles=%u", name, krppc_poll_loops,
             krppc_poll_closed, krppc_poll_limited, krppc_poll_sum[0], krppc_poll_sum[1]);
    if (&krppc_stats[0] != NULL)
        blog("SH2PPC %s compiled=%llu insns=%llu native=%llu words=%llu flushes=%llu enters=%llu fallback=%llu links=%llu unlinks=%llu", name,
             (unsigned long long)krppc_stats[0], (unsigned long long)krppc_stats[1], (unsigned long long)krppc_stats[2],
             (unsigned long long)krppc_stats[3], (unsigned long long)krppc_stats[4], (unsigned long long)krppc_stats[5],
             (unsigned long long)krppc_stats[6], (unsigned long long)krppc_stats[7], (unsigned long long)krppc_stats[8]);
    /* x86: the simulator's cost measure (PowerPC instructions run in generated code, per tag; calls of C per
       signature: ctx = instruction handlers, rd/wr = memory functions) */
    if (&krppc_sim_cat[0] != NULL)
        blog("SH2COST %s insns=%llu stub=%llu body=%llu test=%llu mem=%llu call=%llu runs=%llu c_ctx=%llu c_rd=%llu "
             "c_wr=%llu", name,
             (unsigned long long)krppc_sim_count[0], (unsigned long long)krppc_sim_cat[0],
             (unsigned long long)krppc_sim_cat[1], (unsigned long long)krppc_sim_cat[2],
             (unsigned long long)krppc_sim_cat[3], (unsigned long long)krppc_sim_cat[4],
             (unsigned long long)krppc_sim_count[3], (unsigned long long)krppc_sim_calls[0],
             (unsigned long long)(krppc_sim_calls[1] + krppc_sim_calls[2] + krppc_sim_calls[3]),
             (unsigned long long)(krppc_sim_calls[4] + krppc_sim_calls[5] + krppc_sim_calls[6]));
}

/* ---- run ---- */

/* heartbeat (log_wiiu.h, Wii U): progress = frames run + phases passed; the status line the heartbeat thread prints */
static volatile unsigned hb_progress;
static volatile int hb_run, hb_runs;
static const char *volatile hb_phase = "start";
#ifdef __WIIU__
static void hb_status(char *buf, unsigned size, unsigned *progress)
{
    *progress = hb_progress;
    snprintf(buf, size, "build=%s run=%d/%d label=%s f=%d phase=%s", BENCH_BUILD, hb_run, hb_runs, cfg.label, run.frame_no,
             hb_phase);
}
#endif

#define MAX_RESULTS 64
static char results[MAX_RESULTS][300];
static int n_results;

/* a run starts as from a fresh start */
static void run_reset(void)
{
    run.ahash = run.msum = 0x811c9dc5u;
    rand_reset();	/* every run as from a fresh start */
    run.dupes = run.pictures = 0;
    run.audio_frames = run.total_us = 0;
    run.worst_us = 0;
    run.worst_frame = 0;
    stats_reset();
    run.frame_no = -1;	/* loading */
}

/* the core keeps backup RAM in <saves>: start every run without it, or runs differ */
static void remove_saves(void)
{
    char base[200], *dot, path[700];
    static const char *const kinds[] = {	/* libretro.c: backup RAM and backup cartridge files */
        "%s/kronos/saturn/%s.ram", "%s/kronos/saturn/%s-ext512K.ram", "%s/kronos/saturn/%s-ext1M.ram",
        "%s/kronos/saturn/%s-ext2M.ram", "%s/kronos/saturn/%s-ext4M.ram", "%s/%s.bkr", "%s/%s.bcr" };
    unsigned k;
    snprintf(base, sizeof(base), "%s", cfg.game);
    dot = strrchr(base, '.');
    if (dot)
        *dot = 0;
    for (k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
        snprintf(path, sizeof(path), kinds[k], run.save_dir, base);
        remove(path);
    }
}

/* the disc's product number (the per-game scheduler table), from the image at path */
static void read_disc_product(const char *path)
{
    static bench_game_info gi;
    memset(&gi, 0, sizeof(gi));
    disc_product[0] = 0;
    if (GameInfoFromPath(path, &gi) && !strncmp(gi.system, "SEGA SEGASATURN", 15)) {
        size_t n;
        gi.itemnum[10] = 0;
        snprintf(disc_product, sizeof(disc_product), "%s", gi.itemnum);
        while ((n = strlen(disc_product)) && disc_product[n - 1] == ' ')
            disc_product[n - 1] = 0;
    }
}

/* the GX2 renderer's keys (present=, shotevery=, ...) */
static void setup_renderer(void)
{
    char shots[500];
    snprintf(shots, sizeof(shots), "%s/shots", cfg.bench_dir);
    gxr_set_log(gxr_line);
    gxr_bench_options(cfg.present_on, cfg.shot_every, cfg.shot_ppm ? shots : NULL, cfg.label);
    if (gxr_bench_shot_from)
        gxr_bench_shot_from(cfg.shot_from);
    if (gxr_bench_gpu_ts)
        gxr_bench_gpu_ts(cfg.gpu_ts);
    if (gxr_bench_gx_invalidate)
        gxr_bench_gx_invalidate(cfg.gx_inv);
    if (gxr_bench_present_mode)
        gxr_bench_present_mode(cfg.pres_mode);
    if (gxr_bench_present_tv)
        gxr_bench_present_tv(cfg.tv_size);
    if (gxr_bench_bitmap_ls)
        gxr_bench_bitmap_ls(cfg.bmp_ls);
}

/* the measurement that must be set before the first block is compiled */
static void setup_measure_early(void)
{
    /* profiler: before the first block is compiled (exit sites, code map, marker) */
    krprof_on = cfg.prof_on ? 1 | (cfg.prof_mark ? 2 : 0) : 0;
    if (cfg.prof_on)
        blog("prof on: profstart %d sampler %d Hz profmark %d", cfg.prof_start, cfg.sampler_hz, cfg.prof_mark);
    /* block hotness: before the first block is compiled (a counter in every block); jitreplay needs it */
    if (&krhot_on != NULL)
        krhot_on = cfg.hot_on || cfg.replay_n;
    if (cfg.hot_on || cfg.replay_n)
        blog("hot on: profstart %d jitreplay %d at %d", cfg.prof_start, cfg.replay_n, cfg.replay_at ? cfg.replay_at : cfg.frames - 60);
    if (&krflow_on != NULL)
        krflow_on = cfg.flow_on;
    if (cfg.lockstep[0] && cfg.lockstep[1] == ':' && krlock_open &&
        krlock_open(cfg.lockstep + 2, cfg.lockstep[0] != 'r', cfg.lockstep[0] == 'W') != 0)
        blog("ERROR lockstep: cannot open %s", cfg.lockstep + 2);
    if (&krppc_jdump_on != NULL)
        krppc_jdump_on = cfg.jdump_on;
    if (cfg.flow_on || cfg.jdump_on)
        blog("measure: flow %d jitdump %d (window from profstart %d)", cfg.flow_on, cfg.jdump_on, cfg.prof_start);
#ifdef __WIIU__
    bench_prof_gap = cfg.gap_on;	/* gap=1: the thread census (bench_prof.c) */
#endif
}

/* the recompiler's and block cache's keys (jit*, f4l=, f5=, wnfilter=) */
static void setup_jit(void)
{
    if (cfg.jit_pool > 0 && &krblk_pool_blocks != NULL) {
        krblk_pool_blocks = (unsigned)cfg.jit_pool;
        blog("jitpool %d blocks", cfg.jit_pool);
    }
    if (&krppc_native_mac != NULL)
        krppc_native_mac = cfg.jit_mac;
    if (&krblk_pool_reuse != NULL)
        krblk_pool_reuse = cfg.jit_reuse;
    if (&krblk_revive != NULL)
        krblk_revive = cfg.f5;
    if (!cfg.f5)
        blog("f5 0");
    if (&krblk_pool_evict != NULL)
        krblk_pool_evict = cfg.jit_evict;
    if (!cfg.jit_evict)
        blog("jitevict 0");
    if (&kr_wn_filter != NULL)
        kr_wn_filter = cfg.wn_filter;
    if (!cfg.wn_filter)
        blog("wnfilter 0");
    if (&krppc_bus_fix != NULL)
        krppc_bus_fix = cfg.jit_bus;
    if (&krppc_count_loops != NULL)
        krppc_count_loops = cfg.jit_loop;
    if (&krppc_jump_cache != NULL)
        krppc_jump_cache = cfg.jit_jc;
    if (&krppc_poll_loops != NULL)
        krppc_poll_loops = cfg.f4l;
    if (!cfg.f4l)
        blog("f4l 0");
    if (!cfg.jit_jc)
        blog("jitjc 0");
    if (!cfg.jit_bus || !cfg.jit_loop)
        blog("jitbus %d jitloop %d", cfg.jit_bus, cfg.jit_loop);
    if (!cfg.jit_mac || !cfg.jit_reuse)
        blog("jitmac %d jitreuse %d", cfg.jit_mac, cfg.jit_reuse);
}

/* the game loaded, its state and the input replay in place; 0 when the load failed */
static int load_game(struct retro_game_info *info, int rp_ok, double *fps)
{
    struct retro_system_av_info av;
    char path[700];
    uint64_t t0 = now_us();
    if (!retro_load_game(info)) {
        blog("ERROR load failed: %s", info->path);
        return 0;
    }
    retro_get_system_av_info(&av);
    *fps = av.timing.fps;
    blog("loaded %s in %u ms: %ux%u fps=%.3f rate=%.0f pixfmt=%d", cfg.game, (unsigned)((now_us() - t0) / 1000),
         av.geometry.base_width, av.geometry.base_height, *fps, av.timing.sample_rate, (int)run.pixfmt);
    retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
    if (rp_ok && replay_pads() > 1)	/* a second pad, as the player has it */
        retro_set_controller_port_device(1, RETRO_DEVICE_JOYPAD);
#ifdef __WIIU__
    bench_wiiu_game_start(*fps, av.timing.sample_rate, cfg.audio_on, cfg.pace_on);
#endif

    if (cfg.load_name[0]) {	/* the core runs YabauseInit on its first retro_run: a state loaded before it is wiped */
        run.frame_no = -1;
        retro_run();
    }
    if (cfg.load_name[0] && !state_load_full())
        cfg.frames = 0;
    else if (cfg.load_name[0] && rp_ok)
        replay_after_load();
    if (cfg.audio_dump[0]) {
        snprintf(path, sizeof(path), "%s/shots/%s", cfg.bench_dir, cfg.audio_dump);
        run.audio_file = fopen(path, "wb");
    }
    return 1;
}

/* the port's fast paths and the span scheduler's keys */
static void setup_core_switches(void)
{
    kr_scu_idle = cfg.scu_idle_on;
    kr_scu_dsp = cfg.scu_dsp;
    if (!cfg.scu_dsp)
        blog("scudsp 0");
    kr_dma_fast = cfg.dma_fast;
    if (!cfg.dma_fast)
        blog("dmafast 0");
    kr_scsp_sync = cfg.scsp_sync_on;
    kr_scsp_req = cfg.scsp_req_on;
    kr_scsp_miss = kr_scsp_reqskip = kr_scsp_reqmiss = 0;
    kr_sp_reset_run();
    kr_scsp_pos = cfg.scsp_pos;
    if (cfg.scsp_pos)
        blog("scsppos %d", cfg.scsp_pos);
    krl_on = cfg.ledger_on;	/* ledger=1: the core's time ledger, a LEDGER line with every STATS line */
    if (krl_on)
        krl_window_start();
    kr_sched = cfg.sched_mode;
    kr_sched_q = cfg.sched_q;
    kr_hot_w = cfg.hot_w;
    kr_watch_poll = cfg.w_poll;
    kr_hot_left = 0;
    kr_watch_once = cfg.w_once;
    kr_regcut = cfg.reg_cut;
    kr_wlog = cfg.w_log;
    kr_wlog_g = cfg.w_log_g;
    kr_dma_ev = cfg.dma_ev;
    kr_wl_n = 0;
}

/* the watched pages of watch= (kr_sched 2) */
static void watch_seed_pages(int sched2_only)
{
    char *t, wl[1024];
    snprintf(wl, sizeof(wl), "%s", cfg.watch_list);
    for (t = strtok(wl, ","); t; t = strtok(NULL, ","))
        if ((t[0] == 'm' || t[0] == 's') && (!sched2_only || cfg.sched_mode == 2))
            krblk_watch_page(t[0] == 's', (uint32_t)strtoul(t + 1, NULL, 16));
}

/* timing= and gsched=: the scheduler by the game's table entry */
static void setup_timing(void)
{
    if (cfg.timing_mode == 2) {	/* exact: the 32-cycle lockstep */
        cfg.sched_mode = cfg.g_sched = 0;
        kr_sched = 0;
        blog("timing exact: sched 0");
    } else if (cfg.timing_mode >= 0) {
        cfg.g_sched = 2;
        if (cfg.timing_mode == 1) {
            cfg.sched_q = 64;
            cfg.q_set = 1;
        } else
            cfg.q_set = 0;
    }
    if (cfg.g_sched) {
        const char *pc = Cs2GetCurrentGmaecode();
        if ((!pc || !pc[0]) && disc_product[0])
            pc = disc_product;
        const int gq = cfg.g_sched == 2 ? kr_sched_game(pc, cfg.q_set ? cfg.sched_q : 0, 0) : kr_sched_auto(pc);
        blog("gsched %d product %s: %s q %d", cfg.g_sched, pc ? pc : "-", gq ? (cfg.g_sched == 2 ? "table, wonce" : "table") :
             "not in the table", gq);
        if (gq) {
            cfg.sched_mode = 2;
            cfg.sched_q = gq;
            if (cfg.g_sched == 2)
                cfg.w_once = 1;
        } else if (cfg.g_sched == 2) {	/* not in the table: the scheduler with wonce, no seeds (as the player) */
            cfg.sched_mode = kr_sched = 2;
            cfg.sched_q = kr_sched_q = cfg.q_set ? cfg.sched_q : 512;
            cfg.w_once = kr_watch_once = 1;
        }
        if (cfg.timing_mode >= 0)
            blog("timing %s: q %d", timing_names[cfg.timing_mode], cfg.sched_q);
    }
    if (cfg.sched_mode) {
        blog("sched %d q %d hotw %d wonce %d regcut %d wlog %d wlogg %d dmaev %d watch %s", cfg.sched_mode, cfg.sched_q, cfg.hot_w,
             cfg.w_once, cfg.reg_cut, cfg.w_log, cfg.w_log_g, cfg.dma_ev, cfg.watch_list[0] ? cfg.watch_list : "-");
        watch_seed_pages(1);
    }
}

/* the measurement that starts after the state load */
static void setup_measure_late(int rp_ok)
{
    if (cfg.probe_on)
        krp_reset();
    if (cfg.census_on) {	/* on for the whole run: the render thread counts too */
        krc_reset((uint32_t)cfg.census_from);
        krc_on = 1;
    }
    if (cfg.replay_name[0] && !rp_ok)
        cfg.frames = 0;
    replay_start(cfg.replay_name[0] && rp_ok);
    if (&krplay_nobios != NULL)
        krplay_nobios = cfg.prog[0] != 0;
    if (cfg.play[0] && (strncmp(cfg.play, "w:", 2) || !krplay_open || krplay_open(cfg.play + 2) != 0))	/* after the state load */
        blog("ERROR play: cannot write %s", cfg.play);
    if (cfg.prog[0] && (!cfg.play[0] || !krplay_prog || krplay_prog(cfg.prog) != 0)) {
        blog("ERROR prog: no image %s, or no play=", cfg.prog);
        cfg.frames = 0;
    }
    if (cfg.why_from >= 0 && (!krblk_why_start || krblk_why_start(cfg.why_from) != 0))
        blog("ERROR why: no F5 measurement in this build");
}

/* before a frame: the self test, the measurement windows that start now; 0: the app is closing */
static int frame_begin(void)
{
    if (cfg.jit_selftest && run.frame_no == 1 && krppc_selftest) {
        char st[512];
        const int r = krppc_selftest(st, sizeof(st));
        blog("JITSELFTEST %s %s", r > 0 ? "ERROR" : "result", st);
    }
    if (cfg.prof_on && run.frame_no == cfg.prof_start)	/* profiler: the profile window (tables cleared, ledger snapshot) */
        krprof_begin(cfg.sampler_hz);
    if ((cfg.hot_on || cfg.replay_n) && run.frame_no == cfg.prof_start && krhot_begin)	/* hotness: the window */
        krhot_begin();
    if (cfg.flow_on && run.frame_no == cfg.prof_start && krflow_begin)
        krflow_begin();
    if (cfg.replay_n && krreplay_arm && run.frame_no == (cfg.replay_at ? cfg.replay_at : cfg.frames - 60))
        blog("jitreplay %s: %d blocks picked at frame %d", cfg.label, krreplay_arm(cfg.replay_n), run.frame_no);
#ifdef __WIIU__
    if (!bench_wiiu_running())
        return 0;
    if (run.frame_no == cfg.prof_start)	/* late: the game is up */
        bench_prof_start(cfg.sampler_hz, cfg.spinners_on, cfg.watchdog_on);
#endif
    if (replay_on() || cfg.record_name[0])
        inp_frame(run.frame_no + 1);
    if (gxr_bench_frame)
        gxr_bench_frame(run.frame_no + 1);
    return 1;
}

/* the frame itself, timed */
static void frame_run(void)
{
    uint64_t t0, t1;
    t0 = now_us();
    krp_on = cfg.probe_on;	/* counting only while the core runs (not the hashes or states between frames) */
    retro_run();
    krp_on = 0;
    if (cfg.why_from >= 0 && krwhy_frame)
        krwhy_frame();
    hb_progress++;
    if (run.frame_no == 0 && !cfg.load_name[0] && cfg.sched_mode == 2) {
        /* a boot: the core's init in the first frame (krblk_init) wiped the watched pages; back to the seeds, as
           the player does after its first frame */
        kr_sched_reseed();
        watch_seed_pages(0);
        blog("sched: seeds set again after the first frame (boot)");
    }
    t1 = now_us();
    stats_add(run.frame_no, t1 - t0);
}

/* memdump= after this frame */
static void frame_memdump(void)
{
    char path[700];
    unsigned k;
    FILE *mf;
    snprintf(path, sizeof(path), "%s/shots/%s", cfg.bench_dir, cfg.memdump_name);
    if ((mf = fopen(path, "wb"))) {
        for (k = 0; k < cfg.memdump_len; k++)
            fputc(DMAMappedMemoryReadByte(cfg.memdump_addr + k), mf);
        fclose(mf);
        blog("memdump %s: %x bytes from %08x after frame %d", cfg.memdump_name, cfg.memdump_len, cfg.memdump_addr, run.frame_no + 1);
    }
}

/* saveat=: the state saved (checked, loaded back) after this frame */
static void frame_save(void)
{
    state_save();
    if (cfg.state_check)
        state_roundtrip();
    if (cfg.save_reload) {
        char keep[64];
        snprintf(keep, sizeof(keep), "%s", cfg.load_name);
        snprintf(cfg.load_name, sizeof(cfg.load_name), "%s", cfg.save_name);
        blog("savereload %s: %s", cfg.save_name, state_load_full() ? "loaded back" : "FAILED");
        snprintf(cfg.load_name, sizeof(cfg.load_name), "%s", keep);
    }
}

/* after a frame: CPU / FRAME / STATS lines, the input check, memdump, state save */
static void frame_end(double fps)
{
    if (cfg.cpu_every && (run.frame_no + 1) % cfg.cpu_every == 0 && &krl_cpu_line != NULL) {
        char cl[300];
        krl_cpu_line(cl, sizeof(cl));
        blog("CPU %s f=%d %s", cfg.label, run.frame_no + 1, cl);
    }
    if (cfg.hash_every && (run.frame_no + 1) % cfg.hash_every == 0) {
        if (cfg.mem_hash)
            mem_hash_log();
        blog("FRAME %s f=%d ahash=%08x msum=%08x audio_frames=%u", cfg.label, run.frame_no + 1, run.ahash, run.msum,
             (unsigned)run.audio_frames);
        if (gxr_bench_report)
            gxr_bench_report(cfg.label, run.frame_no + 1);
    }
    if (replay_on() && replay_checks())
        replay_check_frame(run.frame_no + 1);
    if (run.frame_no + 1 == cfg.memdump_at)
        frame_memdump();
    if (run.frame_no + 1 == cfg.save_at)
        frame_save();
    if ((cfg.stat_every && (run.frame_no + 1) % cfg.stat_every == 0) || stats_full()) {
        stats_emit(fps);
#ifdef __WIIU__
        bench_prof_cores(cfg.label, run.frame_no + 1);
        bench_wiiu_audio_stats(cfg.label, run.frame_no + 1);
#endif
    }
#ifdef __WIIU__
    bench_wiiu_frame_end(cfg.pace_on);
#endif
}

/* jitdump=1: every block's code to <dir>/jit_<label>.txt */
static void report_jdump(void)
{
    char path[700];
    FILE *jf;
    snprintf(path, sizeof(path), "%s/jit_%s.txt", cfg.bench_dir, cfg.label);
    if ((jf = fopen(path, "w"))) {
        krppc_jdump(jf, cfg.label, (unsigned)run.frame_no);
        fclose(jf);
    } else
        blog("ERROR jitdump: cannot write %s", path);
    krppc_jdump_on = 0;
}

/* block hotness: HOT lines, every PC to <dir>/hot_<label>.txt */
static void report_hot(void)
{
    char path[700];
    const unsigned hf = run.frame_no > cfg.prof_start ? (unsigned)(run.frame_no - cfg.prof_start) : 0;
    FILE *hf_file;
    krhot_report(cfg.label, hf, probe_line);
    snprintf(path, sizeof(path), "%s/hot_%s.txt", cfg.bench_dir, cfg.label);
    if ((hf_file = fopen(path, "w"))) {
        krhot_dump(hf_file, cfg.label, hf);
        fflush(hf_file);
#ifdef __WIIU__
        fsync(fileno(hf_file));
#endif
        fclose(hf_file);
    } else
        blog("ERROR hot: cannot write %s", path);
}

#ifdef __WIIU__
/* gap=1: <dir>/gap_<label>.txt */
static void report_gap(void)
{
    char path[700];
    FILE *gf;
    snprintf(path, sizeof(path), "%s/gap_%s.txt", cfg.bench_dir, cfg.label);
    if ((gf = fopen(path, "w"))) {
        bench_prof_gap_dump(gf, cfg.label, run.frame_no > cfg.prof_start ? run.frame_no - cfg.prof_start : 0, cfg.sampler_hz);
        fflush(gf);
        fsync(fileno(gf));
        fclose(gf);
    } else
        blog("ERROR gap: cannot write %s", path);
    bench_prof_gap = 0;
}
#endif

/* profiler: the profile to <dir>/prof_<label>.txt */
static void report_prof(void)
{
    char path[700];
    FILE *pf;
    snprintf(path, sizeof(path), "%s/prof_%s.txt", cfg.bench_dir, cfg.label);
    if ((pf = fopen(path, "w"))) {
        krprof_dump(pf, cfg.label, run.frame_no > cfg.prof_start ? run.frame_no - cfg.prof_start : 0, probe_line);
        fflush(pf);
#ifdef __WIIU__
        fsync(fileno(pf));
#endif
        fclose(pf);
    } else
        blog("ERROR prof: cannot write %s", path);
    krprof_on = 0;
}

/* the measurement's reports after the last frame, in this order */
static void run_reports(double fps)
{
    if (cfg.prof_on)
        krprof_end();	/* profiler: the window ends with the last frame (the ledger's partial window folded in) */
    if (cfg.record_name[0])
        record_write(run.frame_no);
    replay_end(cfg.label);
    stats_emit(fps);
    krl_on = 0;
    kr_sched = 0;
    if (cfg.probe_on)
        krp_report(cfg.label, (unsigned)run.frame_no, probe_line);
    if (cfg.lockstep[0] && krlock_report)
        krlock_report(cfg.label, probe_line);
    if (cfg.play[0] && krplay_report)
        krplay_report(cfg.label, probe_line);
    if (cfg.why_from >= 0 && krwhy_report) {
        krwhy_report(cfg.label, probe_line);
        if (&krwhy_on != NULL)
            krwhy_on = 0;
    }
    if (cfg.flow_on && krflow_report) {
        krflow_report(cfg.label, run.frame_no > cfg.prof_start ? (unsigned)(run.frame_no - cfg.prof_start) : 0, probe_line);
        krflow_on = 0;
    }
    if (cfg.jdump_on && krppc_jdump)	/* after krp_report: the probe fold put every count in the images */
        report_jdump();
    if ((cfg.hot_on || cfg.replay_n) && krhot_report)
        report_hot();
#ifdef __WIIU__
    bench_wiiu_audio_stats(cfg.label, run.frame_no);
    bench_prof_stop(cfg.label);
    if (cfg.gap_on)
        report_gap();
#endif
    if (cfg.prof_on)
        report_prof();
    if (gxr_drain) {	/* the render thread finishes the run's pictures */
        gxr_drain();
        gxr_bench_report(cfg.label, run.frame_no);
    }
    if (cfg.census_on) {	/* after the drain: neither thread counts now */
        krc_report(cfg.label, probe_line);
        krc_on = 0;
    }
    sh2blk_report(cfg.label);
    if (kr_scsp_sync)	/* the sound frame: frames whose CD audio level prediction was wrong (must be 0) */
        blog("SCSPSYNC %s miss=%u scspreq=%d reqskip=%u reqmiss=%u", cfg.label, kr_scsp_miss, kr_scsp_req, kr_scsp_reqskip,
             kr_scsp_reqmiss);
    if (kr_scsp_pos) {	/* B9b-2 (krsndpos.h): positional requests, waits, the log, clean reads, misses (must be 0) */
        const kr_sp_stats_t *s = &kr_sp_st;
        blog("SCSPPOS %s mode=%d frames=%u ovl=%u reqs=%u delay_dec=%.1f leftover=%u overflow=%u posw=%u spins=%llu "
             "clean=%u waitr=%u logged=%u reglog=%u logmax=%u logfull=%u syncs=%u reqsite=%u miss=%u first=%u first_after60=%u",
             cfg.label, kr_scsp_pos, s->frames, s->ovl, s->reqs, s->reqs ? (double)s->delay / s->reqs : 0.0, s->leftover,
             s->overflow, s->posw, s->posw_spins, s->clean, s->waitr, s->logged, s->reglog, s->logmax, s->logfull, s->syncs,
             s->reqsite, s->miss, kr_sp_first, s->allframes >= 60 ? kr_sp_first - s->first60 : 0);
    }
    kr_scsp_pos = 0;
    kr_scsp_sync = 0;
}

/* the RESULT line, kept for the summary and appended to <dir>/results.txt */
static void run_result(double fps)
{
    char path[700];
    char *r = results[n_results++];
    FILE *f;
    snprintf(r, sizeof(results[0]),
             "RESULT %s build=%s frames=%d ahash=%08x msum=%08x audio_frames=%u dupes=%u pictures=%u mean_ms=%.2f "
             "speed_pct=%.1f worst_ms=%.1f at=%d",
             cfg.label, BENCH_BUILD, run.frame_no, run.ahash, run.msum, (unsigned)run.audio_frames, run.dupes, run.pictures,
             run.frame_no ? run.total_us / 1000.0 / run.frame_no : 0.0,
             run.total_us ? 100.0 * 1e6 * run.frame_no / (run.total_us * fps) : 0.0, run.worst_us / 1000.0, run.worst_frame);
    blog("%s", r);
    /* the card keeps a copy (fsync: a FAT append is lost at a power-off without it) */
    snprintf(path, sizeof(path), "%s/results.txt", cfg.bench_dir);
    f = fopen(path, "a");
    if (f) {
        fprintf(f, "%s\n", r);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
    }
}

static int run_game(void)
{
    struct retro_game_info info;
    char path[700];
    double fps;
    int rp_ok;

    run_reset();
    if (cfg.fresh_save)
        remove_saves();
    snprintf(path, sizeof(path), "%s/games/%s", cfg.bench_dir, cfg.game);
    memset(&info, 0, sizeof(info));
    info.path = path;
    read_disc_product(path);
    if (gxr_bench_options)
        setup_renderer();
    setup_measure_early();
    setup_jit();
    rp_ok = cfg.replay_name[0] && replay_load();
    if (rp_ok)
        replay_options();
    if (!load_game(&info, rp_ok, &fps))
        return 1;
    setup_core_switches();
    setup_timing();
    setup_measure_late(rp_ok);
    for (run.frame_no = 0; run.frame_no < cfg.frames; run.frame_no++) {
        if (!frame_begin())
            break;
        frame_run();
        frame_end(fps);
    }
    run_reports(fps);
    if (n_results < MAX_RESULTS)
        run_result(fps);
    if (run.audio_file) {
        fclose(run.audio_file);
        run.audio_file = NULL;
    }
    hb_phase = "replay";
    hb_progress++;
    if (cfg.replay_n && krreplay_run)	/* after RESULT: the replays change guest memory */
        krreplay_run(cfg.label, probe_line);
    if (&krhot_on != NULL)
        krhot_on = 0;
    hb_phase = "unload";
    hb_progress++;
    retro_unload_game();
    return 0;
}

#define MAX_RUNS 64
static char run_line[MAX_RUNS][2048];	/* gameplay press scripts run past 1000 characters */

static int read_runs(void)
{
    char path[600];
    FILE *f;
    int n = 0;
    snprintf(path, sizeof(path), "%s/runs.txt", cfg.bench_dir);
    f = fopen(path, "r");
#ifdef __WIIU__
    if (!f)
        f = fopen("fs:/vol/content/runs.txt", "r");
#endif
    if (!f)
        return 0;
    while (n < MAX_RUNS && fgets(run_line[n], sizeof(run_line[n]), f)) {
        char *l = run_line[n];
        size_t len = strlen(l);
        if (len == sizeof(run_line[n]) - 1 && l[len - 1] != '\n') {	/* never split a long line into two runs */
            int c;
            blog("ERROR runs.txt line %d longer than %u characters: skipped", n + 1, (unsigned)sizeof(run_line[n]) - 1);
            while ((c = fgetc(f)) != EOF && c != '\n')
                ;
            continue;
        }
        while (*l == ' ' || *l == '\t')
            l++;
        if (*l && *l != '#' && *l != '\n' && *l != '\r')
            n++;
    }
    fclose(f);
    return n;
}

/* progress.txt: the run to start with at the next launch; ok=1 when the last launch stopped there on purpose
 * (runsperlaunch), ok=0 when that run was started and did not finish */
static int progress_get(int *ok)
{
    char path[600];
    FILE *f;
    int next = 0;
    *ok = 0;
    snprintf(path, sizeof(path), "%s/progress.txt", cfg.bench_dir);
    f = fopen(path, "r");
    if (!f)
        return 0;
    if (fscanf(f, "next=%d ok=%d", &next, ok) < 1)
        next = 0;
    fclose(f);
    return next;
}

static void progress_set(int next, int ok)
{
    char path[600];
    FILE *f;
    snprintf(path, sizeof(path), "%s/progress.txt", cfg.bench_dir);
    f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "next=%d ok=%d\n", next, ok);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

int main(int argc, char **argv);

/* the launch: logging, directories, configuration (keys after <dir> on x86), the run list; the number of runs */
static int bench_start(int argc, char **argv)
{
    char path[600];
    int n_runs;

#ifdef __WIIU__
    (void)argc;
    (void)argv;
    WHBProcInit();
    log_wiiu_open();
    log_wiiu_net(15000);
    log_wiiu_heartbeat_start(10, 30, hb_status);
#else
    if (argc > 1)
        snprintf(cfg.bench_dir, sizeof(cfg.bench_dir), "%s", argv[1]);
#endif
    clock_start();
#ifdef __WIIU__
    blog("anchor main=%08x", (unsigned)(uintptr_t)main);
    codegen_wiiu_register();   /* the SH-2 recompiler's code memory (kronos_sh2core=12); this thread runs the emulation */
#endif
    snprintf(run.sys_dir, sizeof(run.sys_dir), "%s/system", cfg.bench_dir);
    snprintf(run.save_dir, sizeof(run.save_dir), "%s/saves", cfg.bench_dir);
    mkdir(run.save_dir, 0777);
    snprintf(path, sizeof(path), "%s/shots", cfg.bench_dir);
    mkdir(path, 0777);

    defaults();
    read_config();
#ifndef __WIIU__
    {
        int i;
        for (i = 2; i < argc; i++) {
            char tmp[300];
            snprintf(tmp, sizeof(tmp), "%s", argv[i]);
            set_key(tmp);
        }
    }
#endif
    n_runs = read_runs();
    blog("kronos_bench start: build=%s runs=%d dir=%s", BENCH_BUILD, n_runs, cfg.bench_dir);
    return n_runs;
}

/* runsperlaunch reached: the next launch goes on from run i */
static void battery_stop_at(int i, int n_runs)
{
    char np[460];
    FILE *nf;
    progress_set(i, 1);
    /* the app restarts itself for the next run; <dir>/norelaunch (the Cemu scripts, which launch each
       run themselves): back to the menu instead */
    snprintf(np, sizeof(np), "%s/norelaunch", cfg.bench_dir);
    nf = fopen(np, "r");
    relaunch_next = !nf;
    if (nf)
        fclose(nf);
    blog("BATTERY_NEXT run %d of %d at the next launch%s", i + 1, n_runs,
         relaunch_next ? " (relaunching)" : "");
}

/* run i of runs.txt: its keys over the configuration */
static void battery_run(int i, int n_runs)
{
    char *tok, *save = NULL;
    defaults();
    read_config();
    tok = strtok_r(run_line[i], " \t\r\n", &save);
    if (tok)
        snprintf(cfg.label, sizeof(cfg.label), "%s", tok);
    while ((tok = strtok_r(NULL, " \t\r\n", &save)))
        set_key(tok);
    progress_set(i + 1, 0);
#ifdef __WIIU__
    {	/* measurement lines also to <dir>/measure.txt (the UDP log drops lines when it is busy) */
        char mp[460];
        snprintf(mp, sizeof(mp), "%s/measure.txt", cfg.bench_dir);
        log_wiiu_sd_open(mp);
    }
#endif
    hb_run = i + 1;
    hb_runs = n_runs;
    hb_phase = "run";
    hb_progress++;
    blog("RUN_START %d/%d %s game=%s frames=%d", i + 1, n_runs, cfg.label, cfg.game, cfg.frames);
    run_game();
    blog("RUN_END %d/%d %s", i + 1, n_runs, cfg.label);
#ifdef __WIIU__
    log_wiiu_sd_close();
#endif
}

/* the runs of runs.txt from where the last launch stopped (progress.txt), runsperlaunch at a time */
static void battery(int n_runs)
{
    int i, ok, first = progress_get(&ok), done = 0;
    if (first >= n_runs)
        first = 0;
    if (first && ok)
        blog("BATTERY continuing at run %d of %d", first + 1, n_runs);
    else if (first)
        blog("BATTERY resuming at run %d of %d: run %d did not finish", first + 1, n_runs, first);
    for (i = first; i < n_runs; i++) {
        if (done == cfg.runs_per_launch) {	/* the next launch goes on from here */
            battery_stop_at(i, n_runs);
            break;
        }
        done++;
        battery_run(i, n_runs);
#ifdef __WIIU__
        if (!bench_wiiu_running())
            break;
#endif
    }
    if (i >= n_runs) {
        progress_set(0, 1);
        blog("BATTERY_DONE runs=%d", n_runs);
    }
}

#ifdef __WIIU__
/* the app holds before it leaves: UDP drops lines, so the results are repeated every 5 s */
static void bench_wiiu_hold_exit(void)
{
    int i;
    bench_prof_exit();	/* no thread of ours but the frozen render thread runs from here on */
    blog("CEMU_RUN_DONE");
    /* UDP drops lines: repeat the results every 5 s while the app holds before it leaves */
    /* (a relaunch for the next run holds one pass only: each launch's results are repeated by its own hold) */
    for (i = 0; i < (relaunch_next && cfg.hold_s > 5 ? 5 : cfg.hold_s) / 5 && bench_wiiu_running(); i++) {
        int k;
        for (k = 0; k < n_results; k++)
            blog("SUMMARY %d/%d %s", k + 1, n_results, results[k]);
        blog("SUMMARY_END pass=%d", i + 1);
        hb_phase = "hold";
        hb_progress++;
        bench_wiiu_sleep(5000);
    }
    log_wiiu_heartbeat_stop();
    bench_wiiu_finish(cfg.auto_exit, 0, relaunch_next);
    if (gxr_final_shutdown)	/* GX2 goes after ProcUI released the foreground */
        gxr_final_shutdown();
    blog("EXIT_CLEAN gx down, leaving main");
    log_wiiu_close();
    WHBProcShutdown();
}
#endif

int main(int argc, char **argv)
{
    const int n_runs = bench_start(argc, argv);

    if (gxr_bench_shaders_from_text && cfg.shaders_text) {	/* shsrc= is launch-wide: before the render thread starts */
        gxr_bench_shaders_from_text(1);
        blog("shaders: GLSL text (shsrc=1)");
    }
    frontend_install();
    retro_init();
    if (n_runs)
        battery(n_runs);
    else if (cfg.game[0]) {
        opts_log();
        run_game();
    } else
        blog("ERROR no game= in config and no runs.txt");
    retro_deinit();
    blog("BENCH_DONE");
#ifndef __WIIU__
    if (gxr_final_shutdown)
        gxr_final_shutdown();
#endif

#ifdef __WIIU__
    bench_wiiu_hold_exit();
#endif
    return 0;
}
