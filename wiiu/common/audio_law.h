/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* How the AX output follows the emulator (audio_ax.c), as plain arithmetic so that the pacing test
 * (../player/pace_test.c, x86) runs the very same rules against a model of the voices.
 *
 * The emulator writes ahead of the play position and waits when more than `high` samples are queued: that wait is
 * the frame pacing (audio clock). The play rate ("speed", 1.0 = 44.1 kHz) depends on the queue:
 *
 * law 1 (default, high 4096 = 93 ms): 1.0 while at least AUDIO_LOW is queued. The emulator keeps the queue at
 *   `high`, so a game that is fast enough runs at exactly the core's rate (735 samples per frame = 60.000 fps),
 *   and late frames only take from the queue, which the following short frames fill again: up to
 *   high - AUDIO_LOW samples (70 ms of lost time) are absorbed with no change of pitch and made up afterwards;
 *   that is the whole catch-up budget, the emulator never runs ahead of the full queue. Below AUDIO_LOW the game
 *   is behind by more than that: the rate goes down at once, in proportion, to AUDIO_MIN_SPEED at AUDIO_FLOOR,
 *   so a slow stretch plays lower instead of running the queue dry again and again; it glides back when the
 *   queue has refilled.
 * law 0 (the first console pass, high 3072): proportional around 2048 queued with a 0.5 % cap above; pinned at
 *   the cap while the queue was full (60.30 fps), and slow to follow a slow stretch (underrun bursts). */
#ifndef AUDIO_LAW_H
#define AUDIO_LAW_H

#define AUDIO_HIGH_DEFAULT 4096u	/* law 1: samples queued at which the emulator waits (93 ms) */
#define AUDIO_HIGH_OLD 3072u		/* law 0 (70 ms) */
#define AUDIO_MIN_QUEUED 256u		/* below this (6 ms) the voices stop: an underrun */
#define AUDIO_START_OLD 768u		/* law 0: and start again from this much (17 ms) */
#define AUDIO_LOW 1024u			/* law 1: full rate down to here (23 ms) */
#define AUDIO_START_NEW 2048u		/* law 1: the voices start from this much (46 ms) */
#define AUDIO_FLOOR 512u		/* law 1: the rate is AUDIO_MIN_SPEED here and below */
#define AUDIO_MIN_SPEED 0.60f
#define AUDIO_OLD_TARGET 2048u
#define AUDIO_OLD_MAX_SPEED 1.005f

static inline float audio_law_want(int law, unsigned q, unsigned high)
{
	float want;
	if (law == 0) {
		want = 1.0f + 0.5f * ((float)q - (float)AUDIO_OLD_TARGET) / (float)AUDIO_OLD_TARGET;
		return want < AUDIO_MIN_SPEED ? AUDIO_MIN_SPEED : want > AUDIO_OLD_MAX_SPEED ? AUDIO_OLD_MAX_SPEED : want;
	}
	(void)high;
	if (q >= AUDIO_LOW)
		return 1.0f;
	if (q <= AUDIO_FLOOR)
		return AUDIO_MIN_SPEED;
	return AUDIO_MIN_SPEED + (1.0f - AUDIO_MIN_SPEED) * (float)(q - AUDIO_FLOOR) / (float)(AUDIO_LOW - AUDIO_FLOOR);
}

/* one AX frame (3 ms): the rate moves toward the wanted one */
static inline float audio_law_step(int law, float speed, float want)
{
	float k = law != 0 && want < speed ? 0.25f : 0.02f;
	return speed + (want - speed) * k;
}
static inline unsigned audio_law_start(int law) { return law ? AUDIO_START_NEW : AUDIO_START_OLD; }
static inline unsigned audio_law_high(int law) { return law ? AUDIO_HIGH_DEFAULT : AUDIO_HIGH_OLD; }
#endif
