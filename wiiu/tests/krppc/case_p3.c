/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* P3 (H16): the logs of the own programs (krppcu_progs.c), recorded on the emulator's real devices by kronos_bench and checked
 * in (play/ *.krpl), replayed on the interpreter and on the recompiler, with the jump cache and without. First each log is
 * looked through: it starts in exactly the program's image (Work RAM clear elsewhere, no BIOS), and it holds every access,
 * mark and interrupt the program is for. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu_play.h"
#include "krppcu_progs.h"
#include "krplay.h"
#include "krprog.h"
#include "krppc.h"
#include "memory.h"

#if KR_MEASURE

#define MAX_LOG 0x10000u

static const uint8_t *at, *end;
static int cut;	/* the log ended in the middle of a record */

static u32 get(unsigned n)
{
	u32 v = 0;
	if ((size_t)(end - at) < n) {
		cut = 1;
		at = end;
		return 0;
	}
	while (n--)
		v = v << 8 | *at++;
	return v;
}

static void skip(u32 n)
{
	if ((size_t)(end - at) < n) {
		cut = 1;
		at = end;
	} else
		at += n;
}

/* one Work RAM of the start state against the image's: the first difference, or -1 */
static int start_ram(const u8 *want)
{
	u32 i = 0;
	int diff = -1;
	while (i < 0x100000 && !cut) {
		const u32 z = get(4), n = get(4);
		u32 k;
		if (z > 0x100000 - i || n > 0x100000 - i - z || !(z | n)) {
			cut = 1;
			break;
		}
		for (k = 0; k < z + n; k++) {
			const u32 v = k < z ? 0 : get(1);
			if (v != want[i + k] && diff < 0)
				diff = (int)(i + k);
		}
		i += z + n;
	}
	return diff;
}

#define MAX_STEPS 1024
typedef struct { u32 slices[2], acc, ints, ram, marks; } seen;

/* the log's contents against what the program needs; 0, or a failure told */
static void look(struct krppcu_res *r, const krprog *p, const krppcu_log_file *l, seen *s)
{
	static u8 have[MAX_STEPS];	/* per need and step: the sizes seen */
	static u16 mark[512];
	const krprog_need *n;
	unsigned first[32], i, c, k = 0;
	u8 *ram = malloc(0x200000);
	int d, eof = 0;

	memset(s, 0, sizeof(*s));
	memset(have, 0, sizeof(have));
	at = l->at;
	end = l->end;
	cut = 0;
	for (i = 0, n = p->need; n->what && i < 32; n++, i++) {
		first[i] = k;
		k += (n->hi - n->lo + n->step - 1) / n->step;
	}
	if (!ram || n->what || k > MAX_STEPS) {
		krppcu_fail(r, "no_room");
		free(ram);
		return;
	}
	if (end - at > (long)MAX_LOG)
		krppcu_fail(r, "%s log_too_large=%u", p->name, (unsigned)(end - at));
	if (get(4) != KRPLAY_MAGIC || get(4) != KRPLAY_VERSION || get(4) != krplay_layout()) {
		krppcu_fail(r, "%s not_a_log_of_this_version", p->name);
		free(ram);
		return;
	}
	if (get(4) != 0)
		krppcu_fail(r, "%s recorded_with_a_bios", p->name);
	for (c = 0; c < 2; c++) {
		skip(4 * krplay_nfields + 4 * 0x100);
		for (i = 0; i < 0x1000; i++)
			if (get(1)) {
				krppcu_fail(r, "%s cpu%u cache_ram_not_clear at=%u", p->name, c, i);
				break;
			}
		skip(0x1000 - (i < 0x1000 ? i + 1 : i));
	}
	skip(8);
	if (krprog_make(p) != 0)
		krppcu_fail(r, "%s does_not_assemble", p->name);
	krprog_ram(ram, ram + 0x100000);
	for (c = 0; c < 2; c++)
		if ((d = start_ram(ram + 0x100000 * c)) >= 0)
			krppcu_fail(r, "%s start_is_not_the_image %08x (program changed: record again)", p->name,
				    (c ? 0x00200000u : 0x06000000u) + (unsigned)d);
	free(ram);
	while (!cut && !eof && at < end) {
		const u32 tag = get(1), cpu = tag >> 4 & 1, size = tag >> 5;
		u32 a, v;
		switch (tag & 15) {
		case KRPLAY_EOF: eof = 1; break;
		case KRPLAY_SLICE: s->slices[cpu]++; skip(4); break;
		case KRPLAY_STOP: skip(12); break;
		case KRPLAY_READ: case KRPLAY_WRITE:
			a = get(4);
			skip(4);
			v = get(1u << size);
			s->acc++;
			if ((tag & 15) == KRPLAY_WRITE && a == KRPROG_PORT + KRPROG_MARK && s->marks < 512)
				mark[s->marks++] = (u16)v;
			a &= 0x1FFFFFFF;
			for (i = 0, n = p->need; n->what; n++, i++)
				if (a >= n->lo && a < n->hi && (a - n->lo) % n->step == 0)
					have[first[i] + (a - n->lo) / n->step] |= (u8)(((tag & 15) == KRPLAY_WRITE ? 8 : 1) << size);
			break;
		case KRPLAY_MEM: skip(4); v = get(4); s->ram += v; skip(v); break;
		case KRPLAY_STATE: skip(5 * get(1)); break;
		case KRPLAY_ROWS: skip(8); break;
		case KRPLAY_INT: s->ints++; break;
		case KRPLAY_HASH: skip(4); break;
		default: cut = 1;
		}
	}
	if (cut || !eof || at != end)
		krppcu_fail(r, "%s log_broken at=%u", p->name, (unsigned)(at - l->at));
	for (i = 0, n = p->need; n->what; n++, i++)
		for (k = 0; n->lo + k * n->step < n->hi; k++) {
			const u8 h = have[first[i] + k], ops = n->ops & PRW;
			r->n++;
			if (n->ops & KRPPCU_ANY ? !(h & ops) : (h & ops) != ops) {
				krppcu_fail(r, "%s log_without %s %08x sizes=%02x:%02x", p->name, n->what, (unsigned)(n->lo + k * n->step), h, ops);
				break;
			}
		}
	for (i = 0; p->marks[i]; i++) {
		for (k = 0; k < s->marks && mark[k] != p->marks[i]; k++)
			;
		r->n++;
		if (k == s->marks)
			krppcu_fail(r, "%s log_without mark %x", p->name, p->marks[i]);
	}
	if (s->ints < p->ints || s->ram < p->ram || s->slices[1] < p->slices2)
		krppcu_fail(r, "%s log_without ints=%u:%u ram=%u:%u slave_slices=%u:%u", p->name, (unsigned)s->ints, p->ints,
			    (unsigned)s->ram, p->ram, (unsigned)s->slices[1], p->slices2);
}

static void play_log(struct krppcu_res *r, const char *name)
{
	static SH2_struct keep[2];
	const krppcu_log_file *l;
	const krprog *p = NULL;
	krppcu_play_stats st;
	const int jc = krppc_jump_cache;
	char d[200];
	seen s;
	unsigned i;
	int v;

	for (i = 0; i < krprog_count; i++)
		if (!strcmp(krprogs[i].name, name))
			p = &krprogs[i];
	for (l = krppcu_logs; l->name && strcmp(l->name, name); l++)
		;
	r->n++;
	if (!p || !l->name) {
		krppcu_fail(r, "no_log %s (wiiu/tools/krppc-play-record.sh)", name);
		return;
	}
	memcpy(&keep[0], MSH2, sizeof(keep[0]));
	memcpy(&keep[1], SSH2, sizeof(keep[1]));
	look(r, p, l, &s);
	for (v = 0; v < 3; v++) {	/* the interpreter, the recompiler, the same without the jump cache */
		snprintf(krppcu_where, sizeof(krppcu_where), "P3 %s run=%d", name, v);
		krppc_jump_cache = v == 1 ? 1 : v == 2 ? 0 : jc;
		r->n++;
		if (krppcu_play(l->at, (uint32_t)(l->end - l->at), v ? KRPPCU_JIT : KRPPCU_INTERP, &st, d, sizeof(d)))
			krppcu_fail(r, "%s %s jc=%d core:log %s", name, v ? "jit" : "interpreter", krppc_jump_cache, d);
		krppc_jump_cache = jc;
	}
	krppcu_core_init();
	memcpy(MSH2, &keep[0], sizeof(keep[0]));
	memcpy(SSH2, &keep[1], sizeof(keep[1]));
	krppcu_note(r, "%s bytes=%u slices=%u+%u accesses=%u marks=%u ints=%u ram_bytes=%u", name, (unsigned)(l->end - l->at),
		    (unsigned)s.slices[0], (unsigned)s.slices[1], (unsigned)s.acc, (unsigned)s.marks, (unsigned)s.ints, (unsigned)s.ram);
}

#define P3(id, name) void krppcu_##id(struct krppcu_res *r, uint32_t seed) { (void)seed; play_log(r, name); }
#else
#define P3(id, name) void krppcu_##id(struct krppcu_res *r, uint32_t seed) { (void)seed; r->skip = "built_without_the_measurement"; }
#endif
P3(P3a, "p_vdp1")
P3(P3b, "p_vdp2")
P3(P3c, "p_scsp")
P3(P3d, "p_scuirq")
P3(P3e, "p_scudsp")
P3(P3f, "p_smpc")
P3(P3g, "p_cd")
