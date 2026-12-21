/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* AX audio output for the Wii U frontends, see audio_ax.c */
#ifndef AUDIO_AX_H
#define AUDIO_AX_H
#include <stddef.h>
#include <stdint.h>
extern int audio_ax_pace;
extern int audio_ax_law;		/* the play rate rule, audio_law.h (1 default, 0 the first one) */
extern unsigned audio_ax_high;		/* samples queued at which the emulator waits */
extern int (*audio_ax_idle)(void);
/* the core AX is initialised on (0-2; -1: the calling thread). AX runs its frame thread {SYS AX IST} on the core that
   called AXInit, above the app's priorities: 0 (default) keeps it off the emulation core 1. Set before audio_ax_init. */
extern int audio_ax_core;
extern volatile int audio_ax_init_core;	/* the core AXInit ran on (-1 before) */
int audio_ax_init(void);
void audio_ax_shutdown(void);
void audio_ax_reset(void);
void audio_ax_push(const int16_t *data, size_t frames);
int audio_ax_stats(char *out, int size);
extern volatile uint32_t audio_ax_waited_ms;	/* ms slept for pacing so far (1 ms steps) */
extern volatile uint32_t audio_ax_underruns_total, audio_ax_drops_total;	/* since init, never reset */
int audio_ax_queued(void);	/* samples written and not yet played */
#endif
