/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* Wii U side of kronos_bench: frame pacing, the ProcUI exit, and the calls into ../common (AX audio, controllers).
 * No picture yet: the core is built without a renderer (NULLVID) until the GX2 renderer exists. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <sysapp/launch.h>
#include <proc_ui/procui.h>
#include <whb/proc.h>

#include "libretro.h"
#include "audio_ax.h"
#include "bench_wiiu.h"
#include "fsraw_wiiu.h"

#include "log_wiiu.h"
#include "pads_wiiu.h"

/* wiiu/core/thr-wiiu.c */
extern int kronos_wiiu_thread_core[];
extern int kronos_wiiu_thread_prio;

static int audio_ready, pads_ready;
static OSTime next_frame, frame_ticks;

/* Wii U only keys: threadcores=<digits>, one per core thread id in threads.h order, 0-2 or '-' for automatic;
 * threadprio=N; fsraw=0|1 */
int bench_wiiu_key(const char *k, const char *v)
{
    if (!strcmp(k, "threadcores")) {
        int i;
        for (i = 0; v[i] && i < 21; i++)
            kronos_wiiu_thread_core[i] = v[i] >= '0' && v[i] <= '2' ? v[i] - '0' + 1 : 0;
        return 1;
    }
    if (!strcmp(k, "threadprio")) {
        kronos_wiiu_thread_prio = atoi(v);
        return 1;
    }
    if (!strcmp(k, "axcore")) {	/* the core AX is initialised on, -1 the calling thread (audio_ax.h) */
        audio_ax_core = atoi(v);
        return 1;
    }
    if (!strcmp(k, "fsraw")) {	/* 1 (default): disc image reads below the Aroma FS hooks, see fsraw_wiiu.c */
        wiiu_fsraw_on = atoi(v);
        return 1;
    }
    return 0;
}

void bench_wiiu_game_start(double fps, double rate, int audio_on, int pace_on)
{
    (void)rate;
    (void)pace_on;
    if (audio_on && !audio_ready) {
        audio_ax_pace = 0;
        audio_ready = audio_ax_init();
        blog("audio: %s axcore=%d (init ran on core %d)", audio_ready ? "AX up" : "AX init FAILED", audio_ax_core,
             audio_ax_init_core);
    }
    if (!pads_ready) {
        input_init();
        pads_ready = 1;
    }
    frame_ticks = (OSTime)(OSMillisecondsToTicks(1000) / fps);
    next_frame = OSGetSystemTime() + frame_ticks;
}

void bench_wiiu_audio(const int16_t *d, size_t n)
{
    if (audio_ready)
        audio_ax_push(d, n);
}

/* "AUD <label> f=<frame> axcore=<n> initcore=<n> underruns_total= drops_total= aud q=..." (audio_ax_stats) */
void bench_wiiu_audio_stats(const char *label, int frame)
{
    char l[300];
    if (!audio_ready || audio_ax_stats(l, sizeof(l)) <= 0)
        return;
    blog("AUD %s f=%d axcore=%d initcore=%d underruns_total=%u drops_total=%u%s", label, frame, audio_ax_core,
         audio_ax_init_core, (unsigned)audio_ax_underruns_total, (unsigned)audio_ax_drops_total, l);
}

/* the controllers (../common/pads_wiiu.c): every button by its own name, from any of them */
int bench_wiiu_pad(unsigned id)
{
    static const struct { uint32_t pb; unsigned id; } map[] = {
        { PB_B, RETRO_DEVICE_ID_JOYPAD_B }, { PB_A, RETRO_DEVICE_ID_JOYPAD_A },
        { PB_Y, RETRO_DEVICE_ID_JOYPAD_Y }, { PB_X, RETRO_DEVICE_ID_JOYPAD_X },
        { PB_UP, RETRO_DEVICE_ID_JOYPAD_UP }, { PB_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN },
        { PB_LEFT, RETRO_DEVICE_ID_JOYPAD_LEFT }, { PB_RIGHT, RETRO_DEVICE_ID_JOYPAD_RIGHT },
        { PB_L, RETRO_DEVICE_ID_JOYPAD_L }, { PB_R, RETRO_DEVICE_ID_JOYPAD_R },
        { PB_ZL, RETRO_DEVICE_ID_JOYPAD_L2 }, { PB_ZR, RETRO_DEVICE_ID_JOYPAD_R2 },
        { PB_PLUS, RETRO_DEVICE_ID_JOYPAD_START }, { PB_MINUS, RETRO_DEVICE_ID_JOYPAD_SELECT },
    };
    unsigned i;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (map[i].id == id)
            return (input_all & map[i].pb) != 0;
    return 0;
}

int bench_wiiu_running(void)
{
    return WHBProcIsRunning();
}

/* sleep in 100 ms steps, keeping ProcUI served */
void bench_wiiu_sleep(int ms)
{
    int k;
    for (k = 0; k < ms / 100 && WHBProcIsRunning(); k++)
        OSSleepTicks(OSMillisecondsToTicks(100));
}

void bench_wiiu_frame_end(int pace_on)
{
    if (pads_ready)
        input_read();
    if (pace_on) {
        OSTime now = OSGetSystemTime();
        if (now < next_frame)
            OSSleepTicks(next_frame - now);
        else if (now - next_frame > 4 * frame_ticks)
            next_frame = now;	/* far behind: don't try to catch up */
        next_frame += frame_ticks;
    }
}

/* Leave through ProcUI: keep the last lines on the wire for hold_s seconds, ask for the Wii U Menu (autoexit),
 * wait until ProcUI has released the foreground, and only then shut AX down. */
extern void gxr_freeze(void) __attribute__((weak));	/* the GX2 renderer: no GX2 call from here on */
extern void gxr_final_shutdown(void) __attribute__((weak));	/* its thread's WHBGfxShutdown, after ProcUI */

void bench_wiiu_finish(int auto_exit, int hold_s, int relaunch)
{
    int k, last = -1;
    for (k = 0; k < hold_s * 10 && WHBProcIsRunning(); k++)
        OSSleepTicks(OSMillisecondsToTicks(100));
    /* exit order (as the Yabause Wii U player): stop GX2 drawing, ask for the Wii U
       Menu, serve ProcUI until it says exit (each step logged: the console's only record), then shut down */
    if (gxr_freeze)
        gxr_freeze();
    blog("EXIT gx frozen");
    if (relaunch) {	/* battery: the next run starts in a fresh process */
        SYSRelaunchTitle(0, NULL);
        blog("EXIT SYSRelaunchTitle called");
    } else if (auto_exit) {
        SYSLaunchMenu();
        blog("EXIT SYSLaunchMenu called");
    }
    for (k = 0; ; k++) {
        ProcUIStatus st = ProcUIProcessMessages(TRUE);
        if ((int)st != last) {
            blog("EXIT procui status %d after %d ms", (int)st, k * 50);
            last = (int)st;
        }
        if (st == PROCUI_STATUS_EXITING)
            break;
        if (st == PROCUI_STATUS_RELEASE_FOREGROUND)
            ProcUIDrawDoneRelease();
        OSSleepTicks(OSMillisecondsToTicks(50));
    }
    blog("EXIT procui exiting");
    /* as the Yabause player: GX2 first (the render thread's WHBGfxShutdown), then AX */
    if (gxr_final_shutdown)
        gxr_final_shutdown();
    if (audio_ready) {
        audio_ax_shutdown();
        blog("EXIT AX down");
    }
}
