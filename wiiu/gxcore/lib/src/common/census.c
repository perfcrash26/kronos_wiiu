/* gxcore census (census.h): the common census line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gxcore/census.h"

int gxc_census_init(gxc_census *c, const char *guest, const char *dump, uint32_t set_cap)
{
	uint32_t cap = 16, i;
	memset(c, 0, sizeof(*c));
	snprintf(c->guest, sizeof(c->guest), "%s", guest ? guest : "?");
	snprintf(c->dump, sizeof(c->dump), "%s", dump ? dump : "-");
	while (cap < (set_cap ? set_cap : 4096))
		cap <<= 1;
	c->frame_id = 1;
	for (i = 0; i < GXC_CS_N; i++) {
		c->keys[i] = (uint64_t *)calloc(cap, sizeof(uint64_t));
		c->seen[i] = (uint32_t *)calloc(cap, sizeof(uint32_t));
		c->cap[i] = cap;
		if (!c->keys[i] || !c->seen[i]) {
			gxc_census_free(c);
			return 0;
		}
	}
	return 1;
}

void gxc_census_free(gxc_census *c)
{
	int i;
	for (i = 0; i < GXC_CS_N; i++) {
		free(c->keys[i]);
		free(c->seen[i]);
		c->keys[i] = NULL;
		c->seen[i] = NULL;
		c->cap[i] = c->count[i] = c->frame_count[i] = 0;
	}
}

void gxc_census_reset(gxc_census *c)
{
	int i;
	c->frames = c->draws = c->vertices = c->state_cmds = c->nochange_draws = c->fb_switches = c->transfers = 0;
	c->d6_pages = c->d7_pages = c->host_draws_merged = c->host_frames = 0;
	c->overflow = 0;
	c->frame_id = 1;
	for (i = 0; i < GXC_CS_N; i++) {
		if (c->keys[i]) {
			memset(c->keys[i], 0, c->cap[i] * sizeof(uint64_t));
			memset(c->seen[i], 0, c->cap[i] * sizeof(uint32_t));
		}
		c->count[i] = c->frame_count[i] = 0;
		c->frame_sum[i] = 0;
	}
}

/* open addressing over the window's keys; slot value = key + 1 (0 = empty; key ~0 aliases key 0's neighbour,
   harmless for counting); seen = the frame id that last counted the key (frame ids start at 1) */
int gxc_census_key(gxc_census *c, enum gxc_census_set s, uint64_t key)
{
	uint64_t v = key + 1, h;
	uint32_t mask, i, n;
	if ((unsigned)s >= GXC_CS_N || !c->keys[s])
		return 0;
	if (!v)
		v = 1;
	mask = c->cap[s] - 1;
	h = key * 0x9E3779B97F4A7C15ull;
	i = (uint32_t)(h >> 32) & mask;
	for (n = 0; n <= mask; n++, i = (i + 1) & mask) {
		if (c->keys[s][i] == v) {
			if (c->seen[s][i] == c->frame_id)
				return 0;
			c->seen[s][i] = c->frame_id;
			c->frame_count[s]++;
			return GXC_CENSUS_NEW_FRAME;
		}
		if (!c->keys[s][i]) {
			if (c->count[s] * 4 >= c->cap[s] * 3) {	/* 75 % full: stop adding */
				c->overflow++;
				return 0;
			}
			c->keys[s][i] = v;
			c->seen[s][i] = c->frame_id;
			c->count[s]++;
			c->frame_count[s]++;
			return GXC_CENSUS_NEW_FRAME | GXC_CENSUS_NEW_WINDOW;
		}
	}
	c->overflow++;
	return 0;
}

void gxc_census_frame(gxc_census *c)
{
	int i;
	for (i = 0; i < GXC_CS_N; i++) {
		c->frame_sum[i] += c->frame_count[i];
		c->frame_count[i] = 0;
	}
	c->frames++;
	if (!++c->frame_id) {	/* wrapped: no slot may claim the new id */
		for (i = 0; i < GXC_CS_N; i++)
			if (c->seen[i])
				memset(c->seen[i], 0, c->cap[i] * sizeof(uint32_t));
		c->frame_id = 1;
	}
}

/* one value per frame: an integer for one frame, a mean with one decimal for more */
static int put(char *b, size_t n, const char *key, uint64_t v, uint64_t frames)
{
	if (frames <= 1)
		return snprintf(b, n, " %s=%llu", key, (unsigned long long)v);
	return snprintf(b, n, " %s=%.1f", key, (double)v / (double)frames);
}

#define APPEND(expr) do { int k_ = (expr); if (k_ > 0) len += (size_t)k_; if (len >= size) return (int)len; } while (0)

static const char *const set_key[GXC_CS_N] = { "shader_combos", "tex_classes", "textures", "fbs" };

int gxc_census_line(const gxc_census *c, char *buf, size_t size)
{
	size_t len = 0;
	int i;
	if (!size)
		return 0;
	buf[0] = 0;
	APPEND(snprintf(buf, size, "census guest=%s dump=%s", c->guest, c->dump));
	APPEND(put(buf + len, size - len, "draws", c->draws, c->frames));
	APPEND(put(buf + len, size - len, "vertices", c->vertices, c->frames));
	APPEND(put(buf + len, size - len, "state_cmds", c->state_cmds, c->frames));
	APPEND(snprintf(buf + len, size - len, " cmds_per_draw=%.1f", c->draws ? (double)c->state_cmds / (double)c->draws : 0.0));
	APPEND(put(buf + len, size - len, "nochange_draws", c->nochange_draws, c->frames));
	/* distinct sets: one frame (or none closed) prints the window count, as a dump does; more: the per-frame mean */
	for (i = 0; i < GXC_CS_N; i++)
		APPEND(put(buf + len, size - len, set_key[i], c->frames > 1 ? c->frame_sum[i] : c->count[i], c->frames));
	APPEND(put(buf + len, size - len, "fb_switches", c->fb_switches, c->frames));
	APPEND(put(buf + len, size - len, "transfers", c->transfers, c->frames));
	if (c->frames > 1) {
		APPEND(snprintf(buf + len, size - len, " frames=%llu", (unsigned long long)c->frames));
		for (i = 0; i < GXC_CS_N; i++)
			APPEND(snprintf(buf + len, size - len, " %s_win=%u", set_key[i], c->count[i]));
	}
	if (c->overflow)
		APPEND(snprintf(buf + len, size - len, " set_overflow=%u", c->overflow));
	return (int)len;
}

int gxc_census_line_d67(const gxc_census *c, char *buf, size_t size)
{
	size_t len = 0;
	const uint64_t hf = c->host_frames ? c->host_frames : c->frames;
	if (!size)
		return 0;
	buf[0] = 0;
	APPEND(snprintf(buf, size, "census guest=%s dump=%s", c->guest, c->dump));
	APPEND(put(buf + len, size - len, "d6_pages", c->d6_pages, c->frames));
	APPEND(put(buf + len, size - len, "d7_pages", c->d7_pages, c->frames));
	APPEND(put(buf + len, size - len, "host_draws_merged", c->host_draws_merged, hf));
	if (c->frames > 1)
		APPEND(snprintf(buf + len, size - len, " frames=%llu", (unsigned long long)c->frames));
	if (c->host_frames)
		APPEND(snprintf(buf + len, size - len, " host_frames=%llu", (unsigned long long)c->host_frames));
	return (int)len;
}
