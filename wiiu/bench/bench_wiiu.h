/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* Wii U side of kronos_bench, see bench_wiiu.c */
#ifndef BENCH_WIIU_H
#define BENCH_WIIU_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
int bench_wiiu_key(const char *k, const char *v);
void bench_wiiu_game_start(double fps, double rate, int audio_on, int pace_on);
void bench_wiiu_audio(const int16_t *d, size_t n);
void bench_wiiu_audio_stats(const char *label, int frame);	/* an AUD line: the AX output since the last one */
int bench_wiiu_pad(unsigned id);
int bench_wiiu_running(void);
void bench_wiiu_sleep(int ms);
void bench_wiiu_frame_end(int pace_on);
void bench_wiiu_finish(int auto_exit, int hold_s, int relaunch);
/* bench_prof.c */
extern int bench_prof_sampler_cores;
void bench_prof_start(int hz, int spinners, int watchdog);
void bench_prof_cores(const char *label, int frame);
void bench_prof_stop(const char *label);
void bench_prof_exit(void);
/* bench_prof.c: gap=1, the thread census and the samples outside the emulation thread's own context */
extern int bench_prof_gap;
void bench_prof_gap_dump(FILE *f, const char *label, int frames, int hz);
#endif
