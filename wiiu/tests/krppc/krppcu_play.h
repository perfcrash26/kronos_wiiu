/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: the player of a krplay log (wiiu/measure/krplay.h): both SH-2s on one core, the bus lists answered from the log. */
#ifndef KRPPCU_PLAY_H
#define KRPPCU_PLAY_H
#include "krppcu.h"

typedef struct { u32 slices, reads, writes, ints, ram, hashes, frames; } krppcu_play_stats;	/* frames: times the cycles of the master went back to 0, one less than the frames */

/* runs the log on core KRPPCU_JIT or KRPPCU_INTERP from fresh tables. 0: every access of the core was the log's next one
   (CPU, size, address, cycles, a store's value), every slice ended in the log's state, every Work RAM hash is equal.
   Else 1 and the first difference in d. The contexts, Work RAMs and open rows are left as the run ends; st may be NULL */
int krppcu_play(const uint8_t *log, uint32_t size, int core, krppcu_play_stats *st, char *d, unsigned dsize);
/* called with the value of each device access, or NULL */
extern void (*krppcu_play_value)(int write, uint32_t v);
/* called before (begin 1) and after (0) each slice, or NULL */
extern void (*krppcu_play_slice)(SH2_struct *sh, int begin);

/* a log of the caller's start (both Work RAMs, both contexts; the test device on, its state zero) recorded on core
   KRPPCU_JIT or KRPPCU_INTERP: slices of q[i] cycles (the master, then the slave), between(i) after each. The log's
   length; 0: none (an overflow, or a build without the measurement) */
uint32_t krppcu_record(int core, const u8 *high, const u8 *low, const SH2_struct *m, const SH2_struct *s, const u32 *q,
		       int slices, void (*between)(int i), uint8_t *to, uint32_t max);

/* krppcu_game.c (x86 only): a log of a game from a file, on both cores; 0: all the same */
int krppcu_game(const char *log, const char *bios, const char *rep);

#endif
