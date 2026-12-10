/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: replay= / record=, input logs and the scene lines (format in the key list, kronos_bench.c).
 * See bench.h. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "bench.h"

typedef struct { int frame, port; unsigned mask; } inp_ev;
static inp_ev *rp_ev, *rec_ev;
static int rp_n, rp_end, rp_i, rp_on, rp_pads, rec_n, rec_cap;
static unsigned rp_mask[2], rec_last[2];
/* the scene lines (player recordings) */
#define RP_OPTS 32
#define RP_CHECKS 512
static char rp_opt[RP_OPTS][100];
static int rp_n_opt, rp_n_chk, rp_chk_i, rp_chk_ok, rp_chk_first_bad;
static uint32_t rp_bios;
static int rp_timing = -1;	/* the scene's "timing <name>" line (the player's setting), -1 none */
static struct { int frame; uint32_t h[6]; } rp_chk[RP_CHECKS];

static FILE *inp_open(const char *name, const char *mode)
{
    char path[700];
    FILE *f;
    snprintf(path, sizeof(path), "%s/states", cfg.bench_dir);
    if (*mode == 'w')
        mkdir(path, 0777);
    snprintf(path, sizeof(path), "%s/states/%s", cfg.bench_dir, name);
    f = fopen(path, mode);
#ifdef __WIIU__
    if (!f && *mode == 'r') {
        snprintf(path, sizeof(path), "fs:/vol/content/states/%s", name);
        f = fopen(path, mode);
    }
#endif
    return f;
}

int replay_load(void)
{
    char line[200];
    FILE *f = inp_open(cfg.replay_name, "r");
    int cap = 0, last = 0, bad = 0;
    free(rp_ev);
    rp_ev = NULL;
    rp_n = rp_end = rp_i = 0;
    rp_pads = 1;
    rp_n_opt = rp_n_chk = rp_chk_i = rp_chk_ok = 0;
    rp_chk_first_bad = -1;
    rp_bios = 0;
    rp_timing = -1;
    rp_mask[0] = rp_mask[1] = 0;
    if (!f) {
        blog("ERROR replay: no %s", cfg.replay_name);
        return 0;
    }
    while (fgets(line, sizeof(line), f)) {
        int fr, port;
        unsigned mask;
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
            continue;
        if (sscanf(line, "end %d", &fr) == 1) {
            rp_end = fr;
            continue;
        }
        if (sscanf(line, "pads %d", &fr) == 1) {
            rp_pads = fr;
            continue;
        }
        if (!strncmp(line, "opt ", 4)) {
            if (rp_n_opt < RP_OPTS && sscanf(line + 4, "%99s", rp_opt[rp_n_opt]) == 1 && strchr(rp_opt[rp_n_opt], '='))
                rp_n_opt++;
            continue;
        }
        if (!strncmp(line, "timing ", 7)) {
            char t[16] = "";
            sscanf(line + 7, "%15s", t);
            rp_timing = timing_parse(t);
            continue;
        }
        if (sscanf(line, "bios %x", &mask) == 1) {
            rp_bios = mask;
            continue;
        }
        if (!strncmp(line, "check ", 6)) {
            uint32_t *h = rp_chk[rp_n_chk].h;
            if (rp_n_chk < RP_CHECKS && sscanf(line + 6, "%d %x %x %x %x %x %x", &rp_chk[rp_n_chk].frame, &h[0], &h[1],
                                               &h[2], &h[3], &h[4], &h[5]) == 7)
                rp_n_chk++;
            continue;
        }
        if (sscanf(line, "%d %d %x", &fr, &port, &mask) != 3 || port < 0 || port > 1 || fr < last) {
            bad++;
            continue;
        }
        if (rp_n == cap) {
            inp_ev *n = realloc(rp_ev, (cap = cap ? cap * 2 : 1024) * sizeof(*n));
            if (!n)
                break;
            rp_ev = n;
        }
        rp_ev[rp_n].frame = last = fr;
        rp_ev[rp_n].port = port;
        rp_ev[rp_n].mask = mask & 0xffff;
        rp_n++;
    }
    fclose(f);
    blog("replay %s: %d lines, end %d, pads %d, scene: %d options, %d checks%s", cfg.replay_name, rp_n, rp_end, rp_pads,
         rp_n_opt, rp_n_chk, bad ? " (bad lines skipped)" : "");
    if (bad)
        blog("ERROR replay %s: %d lines not understood", cfg.replay_name, bad);
    if (rp_end && cfg.frames > rp_end)
        blog("replay %s: frames=%d runs past the log's end %d (no buttons after it)", cfg.replay_name, cfg.frames, rp_end);
    return 1;
}

/* before frame f (1-based) runs: the replay's masks for it, and the record of what the core gets */
void inp_frame(int f)
{
    int p;
    if (rp_on) {
        while (rp_i < rp_n && rp_ev[rp_i].frame <= f) {
            rp_mask[rp_ev[rp_i].port] = rp_ev[rp_i].mask;
            rp_i++;
        }
        if (rp_end && f > rp_end)
            rp_mask[0] = rp_mask[1] = 0;
    }
    if (!cfg.record_name[0])
        return;
    for (p = 0; p < (rp_on ? rp_pads : 1); p++) {
        unsigned m = (uint16_t)input_state(p, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
        if (m == rec_last[p])
            continue;
        if (rec_n == rec_cap) {
            inp_ev *n = realloc(rec_ev, (rec_cap = rec_cap ? rec_cap * 2 : 1024) * sizeof(*n));
            if (!n)
                return;
            rec_ev = n;
        }
        rec_ev[rec_n].frame = f;
        rec_ev[rec_n].port = p;
        rec_ev[rec_n].mask = m;
        rec_n++;
        rec_last[p] = m;
    }
}

/* the scene's options, before the game loads: a key the run (or config.txt) set itself stays */
void replay_options(void)
{
    int i;
    for (i = 0; i < rp_n_opt; i++) {
        char k[100], *v;
        snprintf(k, sizeof(k), "%s", rp_opt[i]);
        v = strchr(k, '=');
        *v++ = 0;
        if (!get_opt(k))
            set_opt(k, v);
        else if (strcmp(get_opt(k), v))
            blog("replay: %s=%s kept (the scene had %s)", k, get_opt(k), v);
    }
    if (rp_timing >= 0 && !cfg.sched_keys) {
        cfg.timing_mode = rp_timing;
        blog("replay: timing=%s (the scene's)", timing_names[rp_timing]);
    } else if (rp_timing >= 0)
        blog("replay: the run's sched / gsched / timing keys kept (the scene had timing %s)", timing_names[rp_timing]);
}

extern uint8_t *BiosRom;

/* after the scene's state loaded (and its .ext): the BIOS it was recorded with */
void replay_after_load(void)
{
    if (rp_bios) {
        uint32_t h = BiosRom ? hash_bytes(BiosRom, 0x80000) : 0;
        if (h != rp_bios)
            blog("ERROR replay: BIOS fnv %08x, the scene was recorded with %08x", (unsigned)h, (unsigned)rp_bios);
    }
}

/* after frame f: the scene's check hashes for it */
void replay_check(int f, const uint32_t *h)
{
    static const char *const nm[6] = { "hwram", "lwram", "sndram", "vdp1ram", "vdp2ram", "cram" };
    while (rp_chk_i < rp_n_chk && rp_chk[rp_chk_i].frame < f)
        rp_chk_i++;
    if (rp_chk_i < rp_n_chk && rp_chk[rp_chk_i].frame == f) {
        char d[200] = "";
        int k, n = 0;
        for (k = 0; k < 6; k++)
            if (h[k] != rp_chk[rp_chk_i].h[k])
                n += snprintf(d + n, sizeof(d) - n, " %s=%08x/%08x", nm[k], (unsigned)h[k], (unsigned)rp_chk[rp_chk_i].h[k]);
        if (!d[0])
            rp_chk_ok++;
        else if (rp_chk_first_bad < 0)
            rp_chk_first_bad = f;
        blog("REPLAY %s f=%d %s%s", cfg.label, f, d[0] ? "DIFFERS (replay/recorded):" : "matches the recording", d);
        rp_chk_i++;
    }
}

void record_write(int n_frames)
{
    FILE *f = inp_open(cfg.record_name, "w");
    int i;
    if (!f) {
        blog("ERROR record: cannot write %s", cfg.record_name);
        return;
    }
    fprintf(f, "# kronos input log 1: <frame> <port> <mask hex>, held until the port's next line (kronos_bench.c)\n");
    fprintf(f, "# kronos_bench build=%s run=%s game=%s loadstate=%s\n", BENCH_BUILD, cfg.label, cfg.game,
            cfg.load_name[0] ? cfg.load_name : "-");
    fprintf(f, "pads %d\n", rp_on ? rp_pads : 1);
    for (i = 0; i < rec_n; i++)
        fprintf(f, "%d %d %x\n", rec_ev[i].frame, rec_ev[i].port, rec_ev[i].mask);
    fprintf(f, "end %d\n", n_frames);
    fclose(f);
    blog("record %s: %d lines, end %d", cfg.record_name, rec_n, n_frames);
}

/* the scene's check frames that hashevery does not reach (hashes only: msum stays as without replay) */
void replay_check_frame(int f)
{
    uint32_t h[6];
    if (rp_chk_i >= rp_n_chk || rp_chk[rp_chk_i].frame != f || (cfg.hash_every && cfg.mem_hash && f % cfg.hash_every == 0))
        return;
    mem_hashes(h);
    replay_check(f, h);
}

int replay_pads(void)
{
    return rp_pads;
}

void replay_start(int on)
{
    rp_on = on;
    rec_n = 0;
    rec_last[0] = rec_last[1] = ~0u;	/* the first frame writes both ports */
}

int replay_on(void)
{
    return rp_on;
}

unsigned replay_mask(unsigned port)
{
    return rp_mask[port];
}

int replay_checks(void)
{
    return rp_n_chk;
}

void replay_end(const char *label)
{
    if (rp_on && rp_n_chk)
        blog("REPLAY_RESULT %s checks=%d matched=%d first_difference=%d (of %d in the scene)", label, rp_chk_i, rp_chk_ok,
             rp_chk_first_bad, rp_n_chk);
    rp_on = 0;
}
