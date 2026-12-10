/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench: save states, the extended RAM cartridge beside them (.cart) and what states leave out (.ext).
 * See bench.h. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "bench.h"
#include "state_ext.h"	/* <state>.ext: what states leave out (frame count, backup RAM, sound extras) */

extern void *MSH2;
extern void SH2WriteNotify(void *context, uint32_t start, uint32_t length);
extern void krblk_flush_all(void) __attribute__((weak));	/* the recompiler's block pool (krblk.c) */
extern void gxr_bench_after_loadstate(void) __attribute__((weak));	/* the GX2 renderer (wiiu/video/gxr.h) */

static void cart_state(const char *name, int save);

void state_save(void)
{
    char path[700];
    size_t n = retro_serialize_size();
    void *buf = n ? malloc(n) : NULL;
    FILE *f;
    if (!buf || !retro_serialize(buf, n)) {
        blog("ERROR savestate: serialize failed (size %u)", (unsigned)n);
        free(buf);
        return;
    }
    snprintf(path, sizeof(path), "%s/states", cfg.bench_dir);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), "%s/states/%s", cfg.bench_dir, cfg.save_name);
    f = fopen(path, "wb");
    if (f) {
        fwrite(buf, 1, n, f);
        fclose(f);
        blog("savestate %s: %u bytes after frame %d", cfg.save_name, (unsigned)n, run.frame_no + 1);
        cart_state(cfg.save_name, 1);
        strncat(path, ".ext", sizeof(path) - strlen(path) - 1);
        blog("savestate %s.ext: %s", cfg.save_name, state_ext_write(path) ? "written" : "write FAILED");
    } else
        blog("ERROR savestate: cannot write %s", path);
    free(buf);
}

/* statecheck=1 (with savestate): save, load that state, save again and report where the two states differ, by
 * state section. A load that restores everything gives the same bytes back. */
void state_roundtrip(void)
{
    static const char *const tags[] = { "CART", "CS2 ", "MSH2", "SSH2", "SCSP", "SCU ", "SMPC", "VDP1", "VDP2", "OTHR" };
    size_t n = retro_serialize_size(), i, t, ntag = sizeof(tags) / sizeof(tags[0]);
    uint8_t *a = malloc(n), *b = malloc(n);
    size_t start[16];
    if (!a || !b || !retro_serialize(a, n) || !retro_unserialize(a, n) || !retro_serialize(b, n)) {
        blog("ERROR statecheck: round trip failed");
        free(a);
        free(b);
        return;
    }
    for (t = 0; t < ntag; t++) {	/* the sections come in this order */
        size_t from = t ? start[t - 1] + 4 : 0;
        start[t] = n;
        for (i = from; i + 4 <= n; i++)
            if (!memcmp(a + i, tags[t], 4)) {
                start[t] = i;
                break;
            }
    }
    for (t = 0; t < ntag; t++) {
        size_t end = t + 1 < ntag ? start[t + 1] : n, diffs = 0, first = 0;
        for (i = start[t]; i < end; i++)
            if (a[i] != b[i]) {
                if (!diffs)
                    first = i - start[t];
                diffs++;
            }
        blog("statecheck %s at=%u size=%u diffs=%u first=+%u", tags[t], (unsigned)start[t], (unsigned)(end - start[t]),
             (unsigned)diffs, (unsigned)first);
    }
    free(a);
    free(b);
}

static int state_load(void)
{
    char path[700];
    FILE *f;
    long n;
    void *buf;
    int ok;
    snprintf(path, sizeof(path), "%s/states/%s", cfg.bench_dir, cfg.load_name);
    f = fopen(path, "rb");
#ifdef __WIIU__
    if (!f) {
        snprintf(path, sizeof(path), "fs:/vol/content/states/%s", cfg.load_name);
        f = fopen(path, "rb");
    }
#endif
    if (!f) {
        blog("ERROR loadstate: no %s", cfg.load_name);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc(n);
    ok = buf && fread(buf, 1, n, f) == (size_t)n && retro_unserialize(buf, n);
    fclose(f);
    free(buf);
    if (ok) {	/* the load copied work RAM straight in: the SH-2s' decoded code and the recompiler's blocks for the old
                   contents must go (the player found MSHvSF's high work RAM frozen after a load without this) */
        SH2WriteNotify(MSH2, 0x06000000, 0x100000);
        SH2WriteNotify(MSH2, 0x00200000, 0x100000);
        if (krblk_flush_all)
            krblk_flush_all();
    }
    blog("loadstate %s: %ld bytes %s", cfg.load_name, n, ok ? "ok" : "FAILED");
    return ok;
}

/* loadstate: the state, its .cart and .ext beside it, and the renderer told */
int state_load_full(void)
{
    char ep[700], note[160];
    int r;
    if (!state_load())
        return 0;
    cart_state(cfg.load_name, 0);
    snprintf(ep, sizeof(ep), "%s/states/%s.ext", cfg.bench_dir, cfg.load_name);
    r = state_ext_read(ep, note, sizeof(note));
#ifdef __WIIU__
    if (!r) {
        snprintf(ep, sizeof(ep), "fs:/vol/content/states/%s.ext", cfg.load_name);
        r = state_ext_read(ep, note, sizeof(note));
    }
#endif
    if (r)
        blog("%sloadstate %s.ext: %s", r < 0 ? "ERROR " : "", cfg.load_name, note);
    if (gxr_bench_after_loadstate)
        gxr_bench_after_loadstate();
    return 1;
}

/* extended RAM cartridge memory beside a state (<states>/<name>.cart), see the key list above */
static int cart_areas(uint32_t *start, uint32_t *len)
{
    const char *c = get_opt("kronos_addon_cartridge");
    if (c && !strcmp(c, "4M_extended_ram")) {
        start[0] = 0x02400000; len[0] = 0x400000;
        return 1;
    }
    if (c && !strcmp(c, "1M_extended_ram")) {
        start[0] = 0x02400000; len[0] = 0x80000;
        start[1] = 0x02600000; len[1] = 0x80000;
        return 2;
    }
    return 0;
}

static void cart_state(const char *name, int save)
{
    char path[700];
    uint32_t start[2], len[2], k, total = 0;
    int i, n = cart_areas(start, len);
    FILE *f;
    if (!n)
        return;
    snprintf(path, sizeof(path), "%s/states/%s.cart", cfg.bench_dir, name);
    f = fopen(path, save ? "wb" : "rb");
#ifdef __WIIU__
    if (!f && !save) {
        snprintf(path, sizeof(path), "fs:/vol/content/states/%s.cart", name);
        f = fopen(path, "rb");
    }
#endif
    if (!f) {
        if (save)
            blog("ERROR savestate: cannot write %s", path);
        return;	/* no file: the cartridge keeps what it holds, as before */
    }
    for (i = 0; i < n; i++)
        for (k = 0; k < len[i]; k++, total++) {
            if (save)
                fputc(DMAMappedMemoryReadByte(start[i] + k), f);
            else {
                int c = fgetc(f);
                if (c < 0)
                    break;
                DMAMappedMemoryWriteByte(start[i] + k, (uint8_t)c);
            }
        }
    fclose(f);
    blog("%s %s.cart: %u bytes of cartridge RAM", save ? "savestate" : "loadstate", name, (unsigned)total);
}
