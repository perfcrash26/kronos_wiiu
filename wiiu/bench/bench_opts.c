/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: the settings (the key list is in kronos_bench.c). See bench.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bench.h"
#ifdef __WIIU__
#include "bench_wiiu.h"
#endif

/* the settings; the values here are those before the first defaults() (a few keys are not reset by it) */
bench_cfg cfg = {
    .bench_dir = BENCH_DIR_DEFAULT,
    .label = "run",
    .frames = 600, .hash_every = 300, .stat_every = 600,
    .audio_on = 0, .pace_on = 0, .auto_exit = 1, .hold_s = 0, .fresh_save = 1,
    .mem_hash = 1,
    .sched_mode = 0, .sched_q = 64, .hot_w = 512, .w_poll = 1,
    .w_log_g = 32,
    .timing_mode = -1,
    .scu_idle_on = 1, .scsp_sync_on = 1, .scsp_req_on = 1,
#ifdef __WIIU__
    .shot_ppm = 0,
#else
    .shot_ppm = 1,
#endif
    .save_at = -1, .memdump_at = -1,
    .watchdog_on = 1, .prof_start = 120,
    .why_from = -1,
    .runs_per_launch = 1,
    .wn_filter = 1, .dma_fast = 1, .jit_evict = 1, .jit_bus = 1, .jit_loop = 1, .jit_jc = 1, .jit_mac = 1, .jit_reuse = 1,
    .fixed_time = 1527811200,
};

static char opt_key[MAX_OPTS][48], opt_val[MAX_OPTS][48];
static int n_opts;

const char *const timing_names[3] = { "fast", "accurate", "exact" };
int timing_parse(const char *v)
{
    int i;
    for (i = 0; i < 3; i++)
        if (!strcmp(v, timing_names[i]))
            return i;
    return -1;
}

/* ---- options ---- */

void set_opt(const char *k, const char *v)
{
    int i;
    for (i = 0; i < n_opts; i++)
        if (!strcmp(opt_key[i], k))
            break;
    if (i == n_opts) {
        if (n_opts == MAX_OPTS)
            return;
        n_opts++;
    }
    snprintf(opt_key[i], sizeof(opt_key[i]), "%s", k);
    snprintf(opt_val[i], sizeof(opt_val[i]), "%s", v);
}

const char *get_opt(const char *k)
{
    int i;
    for (i = 0; i < n_opts; i++)
        if (!strcmp(opt_key[i], k))
            return opt_val[i];
    return NULL;
}

static int button_id(const char *b)
{
    static const struct { const char *n; int id; } t[] = {
        { "b", RETRO_DEVICE_ID_JOYPAD_B }, { "y", RETRO_DEVICE_ID_JOYPAD_Y },
        { "select", RETRO_DEVICE_ID_JOYPAD_SELECT }, { "start", RETRO_DEVICE_ID_JOYPAD_START },
        { "up", RETRO_DEVICE_ID_JOYPAD_UP }, { "down", RETRO_DEVICE_ID_JOYPAD_DOWN },
        { "left", RETRO_DEVICE_ID_JOYPAD_LEFT }, { "right", RETRO_DEVICE_ID_JOYPAD_RIGHT },
        { "a", RETRO_DEVICE_ID_JOYPAD_A }, { "x", RETRO_DEVICE_ID_JOYPAD_X },
        { "l", RETRO_DEVICE_ID_JOYPAD_L }, { "r", RETRO_DEVICE_ID_JOYPAD_R },
        { "l2", RETRO_DEVICE_ID_JOYPAD_L2 }, { "r2", RETRO_DEVICE_ID_JOYPAD_R2 },
    };
    unsigned i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (!strcmp(t[i].n, b))
            return t[i].id;
    return -1;
}

/* set_key: the run, its output and the picture */
static int key_run(const char *line, char *v)
{
    if (!strcmp(line, "game")) snprintf(cfg.game, sizeof(cfg.game), "%s", v);
    else if (!strcmp(line, "label")) snprintf(cfg.label, sizeof(cfg.label), "%s", v);
    else if (!strcmp(line, "frames")) cfg.frames = atoi(v);
    else if (!strcmp(line, "hashevery")) cfg.hash_every = atoi(v);
    else if (!strcmp(line, "statevery")) cfg.stat_every = atoi(v);
    else if (!strcmp(line, "audio")) cfg.audio_on = atoi(v);
    else if (!strcmp(line, "pace")) cfg.pace_on = atoi(v);
    else if (!strcmp(line, "autoexit")) cfg.auto_exit = atoi(v);
    else if (!strcmp(line, "hold")) cfg.hold_s = atoi(v);
    else if (!strcmp(line, "freshsave")) cfg.fresh_save = atoi(v);
    else if (!strcmp(line, "memhash")) cfg.mem_hash = atoi(v);
    else if (!strcmp(line, "present")) cfg.present_on = atoi(v);
    else if (!strcmp(line, "shotevery")) cfg.shot_every = atoi(v);
    else if (!strcmp(line, "shotfrom")) cfg.shot_from = atoi(v);	/* no pictures before that frame */
    else if (!strcmp(line, "gpu_ts")) cfg.gpu_ts = atoi(v);	/* GPU timestamps, a GPU line per report (GX2) */
    else if (!strcmp(line, "gxinv")) cfg.gx_inv = atoi(v);
    else if (!strcmp(line, "pres")) cfg.pres_mode = atoi(v);	/* frame pacing (gxr_present.h) */
    else if (!strcmp(line, "tv")) cfg.tv_size = atoi(v);	/* TV picture size (gxr_present.h) */
    else
        return 0;
    return 1;
}

/* set_key: the measurement */
static int key_measure(const char *line, char *v)
{
    if (!strcmp(line, "ledger")) cfg.ledger_on = atoi(v);
    else if (!strcmp(line, "probe")) cfg.probe_on = atoi(v);
    else if (!strcmp(line, "census")) cfg.census_on = atoi(v);
    else if (!strcmp(line, "censusfrom")) cfg.census_from = atoi(v);
    else if (!strcmp(line, "hot")) cfg.hot_on = atoi(v);
    else if (!strcmp(line, "jitreplay")) cfg.replay_n = atoi(v);
    else if (!strcmp(line, "jitreplayat")) cfg.replay_at = atoi(v);
    else if (!strcmp(line, "lockstep")) snprintf(cfg.lockstep, sizeof(cfg.lockstep), "%s", v);
    else if (!strcmp(line, "play")) snprintf(cfg.play, sizeof(cfg.play), "%s", v);
    else if (!strcmp(line, "prog")) snprintf(cfg.prog, sizeof(cfg.prog), "%s", v);
    else if (!strcmp(line, "flow")) cfg.flow_on = atoi(v);
    else if (!strcmp(line, "jitdump")) cfg.jdump_on = atoi(v);
    else if (!strcmp(line, "prof")) cfg.prof_on = atoi(v);
    else if (!strcmp(line, "profmark")) cfg.prof_mark = atoi(v);
    else if (!strcmp(line, "gap")) cfg.gap_on = atoi(v);
    else
        return 0;
    return 1;
}

/* set_key: the span scheduler */
static int key_sched(const char *line, char *v)
{
    if (!strcmp(line, "sched")) cfg.sched_mode = atoi(v), cfg.sched_keys = 1;
    else if (!strcmp(line, "q")) cfg.sched_q = atoi(v) > 0 ? atoi(v) : 64, cfg.q_set = 1;
    else if (!strcmp(line, "timing")) {
        cfg.timing_mode = timing_parse(v);
        cfg.sched_keys = 1;
        if (cfg.timing_mode < 0)
            blog("config: bad timing=%s (fast, accurate or exact)", v);
    }
    else if (!strcmp(line, "hotw")) cfg.hot_w = atoi(v);
    else if (!strcmp(line, "wpoll")) cfg.w_poll = atoi(v);
    else if (!strcmp(line, "wonce")) cfg.w_once = atoi(v);
    else if (!strcmp(line, "regcut")) cfg.reg_cut = atoi(v);
    else if (!strcmp(line, "wlog")) cfg.w_log = atoi(v);
    else if (!strcmp(line, "wlogg")) cfg.w_log_g = atoi(v);
    else if (!strcmp(line, "dmaev")) cfg.dma_ev = atoi(v);
    else if (!strcmp(line, "gsched")) cfg.g_sched = atoi(v), cfg.sched_keys = 1;
    else if (!strcmp(line, "m2a")) cfg.w_once = cfg.reg_cut = cfg.w_log = cfg.dma_ev = atoi(v) != 0;
    else if (!strcmp(line, "watch")) snprintf(cfg.watch_list, sizeof(cfg.watch_list), "%s", v);
    else
        return 0;
    return 1;
}

/* set_key: the fast paths, the recompiler and the block cache, shaders */
static int key_core(const char *line, char *v)
{
    if (!strcmp(line, "scuidle")) cfg.scu_idle_on = atoi(v);
    else if (!strcmp(line, "scudsp")) cfg.scu_dsp = atoi(v);
    else if (!strcmp(line, "scspsync")) cfg.scsp_sync_on = atoi(v);
    else if (!strcmp(line, "scspreq")) cfg.scsp_req_on = atoi(v);
    else if (!strcmp(line, "scsppos")) cfg.scsp_pos = atoi(v);
    else if (!strcmp(line, "jitpool")) cfg.jit_pool = atoi(v);
    else if (!strcmp(line, "jitmac")) cfg.jit_mac = atoi(v);
    else if (!strcmp(line, "jitreuse")) cfg.jit_reuse = atoi(v);
    else if (!strcmp(line, "f5")) cfg.f5 = atoi(v);
    else if (!strcmp(line, "wnfilter")) cfg.wn_filter = atoi(v);
    else if (!strcmp(line, "dmafast")) cfg.dma_fast = atoi(v);
    else if (!strcmp(line, "jitevict")) cfg.jit_evict = atoi(v);
    else if (!strcmp(line, "jitbus")) cfg.jit_bus = atoi(v);
    else if (!strcmp(line, "jitloop")) cfg.jit_loop = atoi(v);
    else if (!strcmp(line, "f4l")) cfg.f4l = atoi(v);
    else if (!strcmp(line, "jitjc")) cfg.jit_jc = atoi(v);
    else if (!strcmp(line, "jitselftest")) cfg.jit_selftest = atoi(v);
    else if (!strcmp(line, "cpuevery")) cfg.cpu_every = atoi(v);
    else if (!strcmp(line, "shadercache")) { /* gone with the SD shader cache (offline .gsh): older option files still name it */ }
    else if (!strcmp(line, "shsrc")) cfg.shaders_text = atoi(v);	/* per launch: read before the first run */
    else if (!strcmp(line, "shotppm")) cfg.shot_ppm = atoi(v);
    else if (!strcmp(line, "bmpls")) cfg.bmp_ls = atoi(v);	/* GX2: bitmap line scroll read on linearly (gxr.h) */
    else
        return 0;
    return 1;
}

/* set_key: states, input, the profiler's sampler, the battery */
static int key_state(const char *line, char *v)
{
    if (!strcmp(line, "time")) cfg.fixed_time = (time_t)strtoll(v, NULL, 0);	/* the Saturn clock of the run */
    else if (!strcmp(line, "savestate")) {	/* savestate=<frame>:<name>: write <dir>/states/<name> after that frame */
        if (sscanf(v, "%d:%63s", &cfg.save_at, cfg.save_name) != 2)
            cfg.save_at = -1;
    } else if (!strcmp(line, "statecheck")) cfg.state_check = atoi(v);
    else if (!strcmp(line, "savereload")) cfg.save_reload = atoi(v);
    else if (!strcmp(line, "memdump")) {
        if (sscanf(v, "%d:%x:%x:%63s", &cfg.memdump_at, &cfg.memdump_addr, &cfg.memdump_len, cfg.memdump_name) != 4)
            cfg.memdump_at = -1;
    }
    else if (!strcmp(line, "audiodump")) snprintf(cfg.audio_dump, sizeof(cfg.audio_dump), "%s", v);
    else if (!strcmp(line, "loadstate")) snprintf(cfg.load_name, sizeof(cfg.load_name), "%s", v);
    else if (!strcmp(line, "replay")) snprintf(cfg.replay_name, sizeof(cfg.replay_name), "%s", v);
    else if (!strcmp(line, "record")) snprintf(cfg.record_name, sizeof(cfg.record_name), "%s", v);
    else if (!strcmp(line, "sampler")) cfg.sampler_hz = atoi(v);
#ifdef __WIIU__
    else if (!strcmp(line, "samplercores")) bench_prof_sampler_cores = atoi(v);	/* 1: the sampler covers cores 0 and 2 too */
#endif
    else if (!strcmp(line, "spinners")) cfg.spinners_on = atoi(v);
    else if (!strcmp(line, "watchdog")) cfg.watchdog_on = atoi(v);
    else if (!strcmp(line, "profstart")) cfg.prof_start = atoi(v);
    else if (!strcmp(line, "why")) cfg.why_from = atoi(v);
    else if (!strcmp(line, "runsperlaunch")) cfg.runs_per_launch = atoi(v) > 0 ? atoi(v) : 1;
    else
        return 0;
    return 1;
}

void set_key(char *line)
{
    char *v, *e;
    while (*line == ' ' || *line == '\t')
        line++;
    e = line + strlen(line);
    while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '))
        *--e = 0;
    if (!*line || *line == '#')
        return;
    v = strchr(line, '=');
    if (!v)
        return;
    *v++ = 0;
    if (key_run(line, v) || key_measure(line, v) || key_sched(line, v) || key_core(line, v) || key_state(line, v))
        return;
    if (!strcmp(line, "press")) {
        char b[16];
        int f, len;
        if (sscanf(v, "%d:%15[a-z0-9]:%d", &f, b, &len) == 3 && button_id(b) >= 0 && cfg.n_press < MAX_PRESS) {
            cfg.press[cfg.n_press].frame = f;
            cfg.press[cfg.n_press].id = button_id(b);
            cfg.press[cfg.n_press].len = len;
            cfg.n_press++;
        } else
            blog("config: bad press=%s", v);
    } else if (!strncmp(line, "kronos_", 7))
        set_opt(line, v);
#ifdef __WIIU__
    else if (bench_wiiu_key(line, v))
        ;
#endif
    else
        blog("config: unknown key %s", line);
}

void read_config(void)
{
    char path[600], line[300];
    FILE *f;
    snprintf(path, sizeof(path), "%s/config.txt", cfg.bench_dir);
    f = fopen(path, "r");
#ifdef __WIIU__
    if (!f)
        f = fopen("fs:/vol/content/config.txt", "r");
#endif
    if (!f)
        return;
    while (fgets(line, sizeof(line), f))
        set_key(line);
    fclose(f);
}

void opts_log(void)
{
    int i;
    for (i = 0; i < n_opts; i++)
        blog("opt %s=%s", opt_key[i], opt_val[i]);
}

void defaults(void)
{
    cfg.game[0] = 0;
    snprintf(cfg.label, sizeof(cfg.label), "run");
    cfg.frames = 600;
    cfg.hash_every = 300;
    cfg.stat_every = 600;
    cfg.audio_on = cfg.pace_on = 0;
    cfg.fresh_save = 1;
    cfg.mem_hash = 1;
    cfg.present_on = cfg.shot_every = cfg.gpu_ts = cfg.ledger_on = cfg.gx_inv = cfg.pres_mode = cfg.tv_size = 0;
    cfg.probe_on = 0;
    cfg.census_on = 0;
    cfg.census_from = 60;
    cfg.hot_on = cfg.replay_n = cfg.replay_at = 0;
    cfg.flow_on = cfg.jdump_on = 0;
    cfg.lockstep[0] = cfg.play[0] = cfg.prog[0] = 0;
    cfg.prof_on = cfg.prof_mark = cfg.gap_on = 0;
    cfg.sched_mode = 0;
    cfg.sched_q = 64;
    cfg.hot_w = 512;
    cfg.w_poll = 1;
    cfg.w_once = cfg.reg_cut = cfg.w_log = cfg.dma_ev = cfg.g_sched = 0;
    cfg.timing_mode = -1;
    cfg.q_set = cfg.sched_keys = 0;
    cfg.w_log_g = 32;
    cfg.watch_list[0] = 0;
    cfg.scu_idle_on = 1;
    cfg.scu_dsp = 1;
    cfg.scsp_sync_on = 1;
    cfg.scsp_req_on = 1;
    cfg.scsp_pos = 0;
    cfg.jit_pool = 0;
    cfg.jit_mac = cfg.jit_reuse = 1;
    cfg.f5 = 1;
    cfg.jit_bus = cfg.jit_loop = cfg.jit_jc = 1;
    cfg.f4l = 1;
    cfg.bmp_ls = 1;
    cfg.jit_selftest = 0;
    cfg.cpu_every = 0;
#ifdef __WIIU__
    cfg.shot_ppm = 0;
#else
    cfg.shot_ppm = 1;
#endif
    cfg.fixed_time = 1527811200;
    cfg.save_at = -1;
    cfg.save_reload = 0;
    cfg.memdump_at = -1;
    cfg.state_check = 0;
    cfg.audio_dump[0] = 0;
    cfg.save_name[0] = cfg.load_name[0] = 0;
    cfg.replay_name[0] = cfg.record_name[0] = 0;
    cfg.sampler_hz = cfg.spinners_on = 0;
#ifdef __WIIU__
    bench_prof_sampler_cores = 0;
#endif
    cfg.watchdog_on = 1;
    cfg.prof_start = 120;
    cfg.why_from = -1;
    n_opts = cfg.n_press = 0;
    /* other options: an unanswered option is left as the core initialised it */
    set_opt("kronos_skipframe", "0");
}
