/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* AX audio output for the Wii U frontends (audio=1): the core's 44.1 kHz stereo played by two AX voices, left and
 * right, each looping over a ring of 16-bit samples that AX resamples to 48 kHz for the TV and the GamePad. The
 * emulator writes ahead of the play position in small cache-flushed blocks; the AX frame callback (every 3 ms)
 * tracks the play position and sets the play rate by how much is queued (the rules and their reasons: audio_law.h;
 * tested by ../player/pace_test.c). A full queue makes the emulator wait (audio_ax_pace=1): that holds it to real
 * speed by the audio clock.
 * AXInit and AXQuit run on a helper thread on core audio_ax_core (default 0): AX's frame thread, which runs the
 * callback, lands on that core instead of the emulation core. Every AX voice call is then made by the callback
 * (start_req / reset_req from the emulator); the ring has one producer (the emulator: samples, flush, barrier,
 * write_pos) and one consumer (the callback: play_pos). */
#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <sndcore2/voice.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include "audio_ax.h"
#include "audio_law.h"

#define RING 8192u		/* samples per channel in each voice's loop (186 ms), a power of two */
#define MAX_QUEUED audio_ax_high	/* the emulator keeps at most this much unplayed */
#define MIN_QUEUED AUDIO_MIN_QUEUED	/* below this (6 ms) the voices stop */
#define START_QUEUED audio_law_start(audio_ax_law)	/* and start again from this much */
#define BLOCK 64u		/* samples written and flushed at a time */
#define BASE_RATIO (44100.0f / 48000.0f)
int audio_ax_law = 1;		/* audio_law.h: 1 the current rate rule, 0 the first one */
unsigned audio_ax_high = AUDIO_HIGH_DEFAULT;	/* samples queued at which the emulator waits; set before play */

int audio_ax_pace;		/* 1: a full ring makes the emulator wait (audio-clock pacing); 0: drop instead */
int (*audio_ax_idle)(void);	/* called in the pacing wait; nonzero: it used some time, check again before sleeping */

static int16_t *ring[2];
static AXVoice *voice[2];
static volatile uint32_t write_pos, play_pos;
static volatile int playing, ax_ready;	/* playing: written by the callback only */
static volatile int start_req, reset_req;	/* the emulator asks the callback to start / stop the voices */
int audio_ax_core = 0;
volatile int audio_ax_init_core = -1;
static int16_t block[2][BLOCK];
static uint32_t block_fill;
static float speed = 1.0f, applied = 1.0f;
static volatile float speed_sum;
static volatile uint32_t speed_n, consumed;
static volatile int output_stalled;
/* since the last audio_ax_stats() */
static volatile uint32_t st_underruns, st_drops, st_waits_ms, st_stalls, st_qmin = RING, st_qmax;
volatile uint32_t audio_ax_waited_ms;	/* pacing waits so far, never reset (per-frame differences) */
volatile uint32_t audio_ax_underruns_total, audio_ax_drops_total;	/* never reset (the player's pacing line) */
static uint32_t st_peak;
static volatile float st_speed_min = 1.0f;

static inline uint32_t queued(void) { return (write_pos - play_pos) & (RING - 1); }
int audio_ax_queued(void) { return ax_ready ? (int)queued() : 0; }

static void start_voices(void)	/* the callback */
{
	uint32_t p = play_pos;
	int ch;
	for (ch = 0; ch < 2; ch++) {
		AXVoiceBegin(voice[ch]);
		AXSetVoiceCurrentOffset(voice[ch], p);
		AXSetVoiceState(voice[ch], AX_VOICE_STATE_PLAYING);
		AXVoiceEnd(voice[ch]);
	}
	playing = 1;
}

static void frame_callback(void)
{
	static uint32_t frames, playing_frames, still;
	AXVoiceOffsets o;
	uint32_t pos, q, w;
	float want;
	int ch;
	if (!ax_ready)
		return;
	if (reset_req) {	/* audio_ax_reset */
		AXSetVoiceState(voice[0], AX_VOICE_STATE_STOPPED);
		AXSetVoiceState(voice[1], AX_VOICE_STATE_STOPPED);
		playing = 0;
		start_req = 0;
		reset_req = 0;
		return;
	}
	AXGetVoiceOffsets(voice[0], &o);
	pos = o.currentOffset & (RING - 1);
	consumed += (pos - play_pos) & (RING - 1);
	playing_frames += playing;
	if (++frames == 333) {	/* AX frames are 3 ms: about a second */
		output_stalled = playing_frames > 300 && consumed < 20000;
		frames = playing_frames = consumed = 0;
	}
	still = playing && pos == play_pos ? still + 1 : 0;
	play_pos = pos;
	w = write_pos;	/* once: the samples before it are flushed (write_block's barrier) */
	q = (w - pos) & (RING - 1);
	if (!playing && start_req) {	/* write_block: enough queued */
		start_req = 0;
		if (q >= START_QUEUED) {
			start_voices();
			still = 0;
		}
		return;
	}
	if (playing) {
		if (q < st_qmin)
			st_qmin = q;
		if (q > st_qmax)
			st_qmax = q;
	}
	if (still >= 30)
		st_stalls++;
	if (playing && (q < MIN_QUEUED || still >= 30)) {
		AXSetVoiceState(voice[0], AX_VOICE_STATE_STOPPED);
		AXSetVoiceState(voice[1], AX_VOICE_STATE_STOPPED);
		playing = 0;
		st_underruns++;
		audio_ax_underruns_total++;
		return;
	}
	if (!playing)
		return;
	want = audio_law_want(audio_ax_law, q, audio_ax_high);
	speed = audio_law_step(audio_ax_law, speed, want);
	if (speed < st_speed_min)
		st_speed_min = speed;
	if (speed - applied > 0.0005f || applied - speed > 0.0005f) {
		applied = speed;
		for (ch = 0; ch < 2; ch++) {
			AXVoiceBegin(voice[ch]);
			AXSetVoiceSrcRatio(voice[ch], BASE_RATIO * speed);
			AXVoiceEnd(voice[ch]);
		}
	}
	speed_sum = speed_sum + speed;
	speed_n = speed_n + 1;
}

/* stop and free the voices, quit AX, free the rings (after a failed init too) */
static void ax_release(void)
{
	int ch;
	for (ch = 0; ch < 2; ch++)
		if (voice[ch]) {
			AXSetVoiceState(voice[ch], AX_VOICE_STATE_STOPPED);
			AXFreeVoice(voice[ch]);
			voice[ch] = NULL;
		}
	AXQuit();
	for (ch = 0; ch < 2; ch++) {
		free(ring[ch]);
		ring[ch] = NULL;
	}
}

static int ax_init_here(void)
{
	AXInitParams init;
	int ch;
	audio_ax_init_core = (int)OSGetCoreId();
	memset(&init, 0, sizeof(init));
	init.renderer = AX_INIT_RENDERER_48KHZ;
	AXInitWithParams(&init);
	for (ch = 0; ch < 2; ch++) {
		AXVoiceVeData ve = { 0x8000, 0 };
		AXVoiceDeviceMixData mix[6];
		AXVoiceOffsets o;
		ring[ch] = memalign(0x100, RING * sizeof(int16_t));
		voice[ch] = AXAcquireVoice(31, NULL, NULL);
		if (!ring[ch] || !voice[ch]) {
			ax_release();
			return 0;
		}
		memset(ring[ch], 0, RING * sizeof(int16_t));
		DCFlushRange(ring[ch], RING * sizeof(int16_t));
		AXVoiceBegin(voice[ch]);
		AXSetVoiceType(voice[ch], 0);
		AXSetVoiceVe(voice[ch], &ve);
		memset(mix, 0, sizeof(mix));
		mix[ch].bus[0].volume = 0x8000;	/* left voice to channel 0, right to 1, TV and GamePad */
		AXSetVoiceDeviceMix(voice[ch], AX_DEVICE_TYPE_TV, 0, mix);
		AXSetVoiceDeviceMix(voice[ch], AX_DEVICE_TYPE_DRC, 0, mix);
		memset(&o, 0, sizeof(o));
		o.dataType = AX_VOICE_FORMAT_LPCM16;
		o.loopingEnabled = AX_VOICE_LOOP_ENABLED;
		o.endOffset = RING - 1;
		o.data = ring[ch];
		AXSetVoiceOffsets(voice[ch], &o);
		AXSetVoiceSrcType(voice[ch], AX_VOICE_SRC_TYPE_LINEAR);
		AXSetVoiceSrcRatio(voice[ch], BASE_RATIO);
		AXSetVoiceState(voice[ch], AX_VOICE_STATE_STOPPED);
		AXVoiceEnd(voice[ch]);
	}
	AXRegisterAppFrameCallback(frame_callback);
	ax_ready = 1;
	return 1;
}

static int ax_shutdown_here(void)
{
	AXDeregisterAppFrameCallback(frame_callback);
	ax_release();
	return 0;
}

/* run fn on a short-lived thread on core audio_ax_core (AX's frame thread follows the core that called AXInit) and
   wait for it; -1, or no thread: on the calling thread */
static int (*ax_fn)(void);
static int ax_thread(int argc, const char **argv)
{
	(void)argc;
	(void)argv;
	return ax_fn();
}

static int ax_on_core(int (*fn)(void))
{
	static OSThread th __attribute__((aligned(16)));
	static uint8_t stack[16 * 1024] __attribute__((aligned(16)));
	static const OSThreadAttributes aff[3] = { OS_THREAD_ATTRIB_AFFINITY_CPU0, OS_THREAD_ATTRIB_AFFINITY_CPU1,
						   OS_THREAD_ATTRIB_AFFINITY_CPU2 };
	int rc = 0;
	if (audio_ax_core < 0 || audio_ax_core > 2)
		return fn();
	ax_fn = fn;
	if (!OSCreateThread(&th, ax_thread, 0, NULL, stack + sizeof(stack), sizeof(stack), 16,
			    aff[audio_ax_core]))
		return fn();
	OSSetThreadName(&th, "kronos ax init");
	OSResumeThread(&th);
	OSJoinThread(&th, &rc);
	return rc;
}

int audio_ax_init(void)
{
	return ax_on_core(ax_init_here);
}

void audio_ax_shutdown(void)
{
	if (!ax_ready)
		return;
	ax_ready = 0;
	ax_on_core(ax_shutdown_here);
}

/* between games: silence (the callback stops the voices), empty ring */
void audio_ax_reset(void)
{
	if (!ax_ready)
		return;
	start_req = 0;
	reset_req = 1;
	__sync_synchronize();
	write_pos = play_pos;
	block_fill = 0;
}

static void write_block(void)
{
	uint32_t w;
	int ch, i;
	if (!playing && queued() >= START_QUEUED)
		start_req = 1;	/* a stall stops the voices with the ring full */
	if (queued() + BLOCK > MAX_QUEUED) {
		/* wait for room, a millisecond at a time, never long: a stopped or stalled voice frees nothing */
		for (i = 0; i < 50 && audio_ax_pace && playing && !output_stalled && queued() + BLOCK > MAX_QUEUED; i++) {
			/* the wait is idle time on the emulation core: deferred JIT compiles go there first */
			if (audio_ax_idle && audio_ax_idle()) {
				i--;
				continue;
			}
			OSSleepTicks(OSMillisecondsToTicks(1));
			st_waits_ms++;
			audio_ax_waited_ms++;
		}
		if (queued() + BLOCK > MAX_QUEUED) {
			st_drops++;
			audio_ax_drops_total++;
			return;
		}
	}
	w = write_pos;
	for (ch = 0; ch < 2; ch++) {	/* BLOCK divides RING: a block never wraps */
		memcpy(&ring[ch][w], block[ch], BLOCK * sizeof(int16_t));
		DCFlushRange(&ring[ch][w], BLOCK * sizeof(int16_t));
	}
	__sync_synchronize();	/* the samples before write_pos, for the callback on another core */
	write_pos = (w + BLOCK) & (RING - 1);
	if (!playing && queued() >= START_QUEUED)
		start_req = 1;	/* the callback starts the voices */
}

/* interleaved stereo frames from the core (native-endian int16, as AX's LPCM16 wants on this big-endian CPU) */
void audio_ax_push(const int16_t *data, size_t frames)
{
	size_t i;
	if (!ax_ready)
		return;
	for (i = 0; i < frames; i++) {
		int16_t l = data[2 * i], r = data[2 * i + 1];
		uint32_t al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
		if (al > st_peak)
			st_peak = al;
		if (ar > st_peak)
			st_peak = ar;
		block[0][block_fill] = l;
		block[1][block_fill] = r;
		if (++block_fill == BLOCK) {
			block_fill = 0;
			write_block();
		}
	}
}

/* " aud q=N qmin= qmax= underruns= drops= wait_ms= stalls= speed=% peak=" for the stats line, then reset */
int audio_ax_stats(char *out, int size)
{
	uint32_t n = speed_n;
	int len;
	if (!ax_ready)
		return 0;
	len = snprintf(out, size, " aud q=%u qmin=%u qmax=%u underruns=%u drops=%u wait_ms=%u stalls=%u speed=%.1f%% speedmin=%.1f%% peak=%u",
		       queued(), st_qmin == RING ? 0 : st_qmin, st_qmax, st_underruns, st_drops, st_waits_ms, st_stalls,
		       n ? speed_sum / n * 100.0f : 100.0f, st_speed_min * 100.0f, st_peak);
	st_speed_min = 1.0f;
	st_underruns = st_drops = st_waits_ms = st_stalls = st_qmax = 0;
	st_qmin = RING;
	st_peak = 0;
	speed_sum = 0;
	speed_n = 0;
	return len;
}
