/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: frame-time statistics (STATS lines, LEDGER lines with ledger=1). See bench.h. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bench.h"
#include "krledger.h"

/* ---- frame time statistics ---- */

static uint32_t times[MAX_TIMES];
static int n_times;

void stats_reset(void)
{
    n_times = 0;
}

void stats_add(int frame, uint64_t us)
{
    if (n_times < MAX_TIMES)
        times[n_times++] = (uint32_t)us;
    run.total_us += us;
    if ((uint32_t)us > run.worst_us) {
        run.worst_us = (uint32_t)us;
        run.worst_frame = frame;
    }
}

int stats_full(void)
{
    return n_times == MAX_TIMES;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

void stats_emit(double fps)
{
    uint64_t sum = 0;
    int i;
    if (!n_times)
        return;
    for (i = 0; i < n_times; i++)
        sum += times[i];
    qsort(times, n_times, sizeof(times[0]), cmp_u32);
    {
        /* frame-time histogram: under 16.7 / 20 / 25 / 33.4 / 50 ms / slower */
        static const uint32_t edge[5] = { 16700, 20000, 25000, 33400, 50000 };
        int hist[6] = { 0 }, b;
        for (i = 0; i < n_times; i++) {
            for (b = 0; b < 5 && times[i] >= edge[b]; b++)
                ;
            hist[b]++;
        }
        blog("STATS %s f=%d n=%d mean_ms=%.2f med_ms=%.2f p99_ms=%.2f max_ms=%.2f speed_pct=%.1f "
             "hist=%d/%d/%d/%d/%d/%d", cfg.label, run.frame_no, n_times,
             sum / 1000.0 / n_times, times[n_times / 2] / 1000.0, times[n_times * 99 / 100] / 1000.0,
             times[n_times - 1] / 1000.0, 100.0 * 1e6 * n_times / (sum * fps), hist[0], hist[1], hist[2], hist[3],
             hist[4], hist[5]);
    }
    n_times = 0;
    if (krl_on) {	/* ledger=1: the same window (LEDGER2 first: krl_report resets the times) */
        char l[400], l2[2000], *p = l2, *cut;
        double wall;
        int part = 0;
        krl_report2(l2, sizeof(l2));
        krl_report(l, sizeof(l), &wall);
        blog("LEDGER %s f=%d wall=%.1f %s", cfg.label, run.frame_no, wall, l);
        /* LEDGER2, LEDGER2b, LEDGER2c...: Cemu's log keeps about 270 characters of a line */
        while (*p) {
            cut = strlen(p) > 200 ? strchr(p + 180, ' ') : NULL;
            if (cut)
                *cut++ = 0;
            if (part == 0)
                blog("LEDGER2 %s f=%d %s", cfg.label, run.frame_no, p);
            else
                blog("LEDGER2%c %s f=%d %s", 'a' + part, cfg.label, run.frame_no, p);
            part++;
            p = cut ? cut : p + strlen(p);
        }
    }
}
