/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: the libretro callbacks, the audio hash and the memory hashes. See bench.h. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "bench.h"
#include "krledger.h"	/* KRL_TIME: the frontend's audio time in the core's ledger */
#ifdef __WIIU__
#include "bench_wiiu.h"
#endif

/* the run's measures; the values here are those before the first run */
bench_run run = {
    .pixfmt = RETRO_PIXEL_FORMAT_0RGB1555,
    .ahash = 0x811c9dc5u, .msum = 0x811c9dc5u,
};
int bench_frame(void) { return run.frame_no; }

static inline uint32_t fnv16(uint32_t h, uint16_t v)
{
    h = (h ^ (v & 0xff)) * 0x01000193u;
    return (h ^ (v >> 8)) * 0x01000193u;
}

static bool environment(unsigned cmd, void *data)
{
    switch (cmd & 0xffff) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = run.sys_dir;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)data = run.save_dir;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        run.pixfmt = *(const enum retro_pixel_format *)data;
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = core_log;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *v = data;
        v->value = get_opt(v->key);
        return v->value != NULL;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *(bool *)data = false;
        return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool *)data = true;
        return true;
    default:
        return false;
    }
}

/* NULLVID: every frame is a repeat (data NULL); a picture would only be counted */
static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
    (void)w;
    (void)h;
    (void)pitch;
    if (!data)
        run.dupes++;
    else
        run.pictures++;
}

static size_t audio_batch_body(const int16_t *d, size_t n);
static size_t audio_batch(const int16_t *d, size_t n)	/* ledger: the frontend's audio time (hash + AX push) */
{
    size_t r;
    KRL_TIME(KRL_FRONT_AUDIO, r = audio_batch_body(d, n));
    return r;
}

static size_t audio_batch_body(const int16_t *d, size_t n)
{
    size_t i;
    for (i = 0; i < n * 2; i++)
        run.ahash = (run.ahash ^ (uint16_t)d[i]) * 0x01000193u;
    if (run.audio_file)
        for (i = 0; i < n * 2; i++) {
            fputc(d[i] & 0xff, run.audio_file);
            fputc((d[i] >> 8) & 0xff, run.audio_file);
        }
    run.audio_frames += n;
#ifdef __WIIU__
    if (cfg.audio_on)
        bench_wiiu_audio(d, n);
#endif
    return n;
}

static void audio_sample(int16_t l, int16_t r)
{
    int16_t s[2] = { l, r };
    audio_batch(s, 1);
}

static void input_poll(void) {}

int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
    int i;
    int16_t mask = 0;
    (void)index;
    if (replay_on()) {	/* replay=: the log alone, both ports */
        if (port > 1 || (device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD)
            return 0;
        return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t)replay_mask(port) : (int16_t)((replay_mask(port) >> id) & 1);
    }
    if (port != 0 || (device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD)
        return 0;
    for (i = 0; i < cfg.n_press; i++)
        if (run.frame_no >= cfg.press[i].frame && run.frame_no < cfg.press[i].frame + cfg.press[i].len) {
            if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
                mask |= 1 << cfg.press[i].id;
            else if ((int)id == cfg.press[i].id)
                return 1;
        }
#ifdef __WIIU__
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK) {
        unsigned b;
        for (b = 0; b < 16; b++)
            if (bench_wiiu_pad(b))
                mask |= 1 << b;
        return mask;
    }
    return bench_wiiu_pad(id);
#else
    return id == RETRO_DEVICE_ID_JOYPAD_MASK ? mask : 0;
#endif
}

void frontend_install(void)
{
    retro_set_environment(environment);
    retro_set_video_refresh(video_refresh);
    retro_set_audio_sample(audio_sample);
    retro_set_audio_sample_batch(audio_batch);
    retro_set_input_poll(input_poll);
    retro_set_input_state(input_state);
}

/* ---- memhash=1: hashes of the emulated memory with every FRAME line. Work RAM and sound RAM are kept as
 * host-order 16-bit words (T2 memory) and hashed by value; VDP1/VDP2 RAM are kept in Saturn byte order (T1) and
 * hashed by bytes; colour RAM is T2. Read straight from the arrays: a bus read could change timing state. */

extern uint8_t *HighWram, *LowWram, *SoundRam, *Vdp1Ram, *Vdp2Ram, *Vdp2ColorRam;

uint32_t hash_bytes(const uint8_t *p, size_t n)
{
    uint32_t h = 0x811c9dc5u;
    size_t i;
    if (!p)
        return 0;
    for (i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x01000193u;
    return h;
}

static uint32_t hash_words(const uint8_t *p, size_t n)
{
    const uint16_t *w = (const uint16_t *)p;
    uint32_t h = 0x811c9dc5u;
    size_t i;
    if (!p)
        return 0;
    for (i = 0; i < n / 2; i++)
        h = fnv16(h, w[i]);
    return h;
}

void mem_hashes(uint32_t h[6])
{
    h[0] = hash_words(HighWram, 0x100000);
    h[1] = hash_words(LowWram, 0x100000);
    h[2] = hash_words(SoundRam, 0x80000);
    h[3] = hash_bytes(Vdp1Ram, 0x80000);
    h[4] = hash_bytes(Vdp2Ram, 0x80000);
    h[5] = hash_words(Vdp2ColorRam, 0x1000);
}

void mem_hash_log(void)
{
    uint32_t h[6];
    int i;
    mem_hashes(h);
    for (i = 0; i < 6; i++)
        run.msum = (run.msum ^ h[i]) * 0x01000193u;
    blog("MEM %s f=%d hwram=%08x lwram=%08x sndram=%08x vdp1ram=%08x vdp2ram=%08x cram=%08x", cfg.label, run.frame_no + 1,
         h[0], h[1], h[2], h[3], h[4], h[5]);
    if (replay_on())
        replay_check(run.frame_no + 1, h);
}

