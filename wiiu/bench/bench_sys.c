/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: the fixed clock and rand() (runs repeat and both builds agree), the log. See bench.h. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "bench.h"
#ifdef __WIIU__
#include <coreinit/time.h>
#endif

/* ---- time: fixed wall clock and rand() so runs repeat and both builds agree ---- */

uint64_t now_us(void)
{
#ifdef __WIIU__
    return (uint64_t)OSTicksToMicroseconds(OSGetSystemTime());
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000;
#endif
}

/* time=<epoch seconds>: cfg.fixed_time */
time_t time(time_t *t)
{
    time_t v = cfg.fixed_time;
    if (t)
        *t = v;
    return v;
}

static uint32_t rand_state = 1;
void srand(unsigned seed) { rand_state = seed; }
int rand(void)
{
    rand_state = rand_state * 1103515245u + 12345u;
    return (int)((rand_state >> 1) & 0x7fffffff);
}

void rand_reset(void)
{
    rand_state = 1;
}

/* ---- logging ---- */

static uint64_t start_us;

void clock_start(void)
{
    start_us = now_us();
}

#ifndef __WIIU__	/* the Wii U build logs through ../common/log_wiiu.c */
void blog(const char *fmt, ...)
{
    char buf[1000];
    va_list ap;
    uint64_t t = now_us() - start_us;
    int n = snprintf(buf, sizeof(buf), "[kronos +%u.%03u] ", (unsigned)(t / 1000000), (unsigned)(t / 1000 % 1000));
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
    n = (int)strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
        buf[--n] = 0;
    puts(buf);
    fflush(stdout);
}
#endif

void core_log(enum retro_log_level level, const char *fmt, ...)
{
    char buf[800];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    blog("core%d: %s", (int)level, buf);
}
