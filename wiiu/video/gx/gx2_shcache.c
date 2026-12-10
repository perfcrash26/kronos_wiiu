/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* GX2 shader cache on the card: CafeGLSL takes 5 s for the compose program
 * at every launch. One file per program, <dir>/<hash>.gxs: a magic, a tag (CafeGLSL version and the shader struct
 * sizes: another build's files are recompiled), then the vertex and the pixel shader. The shader structs are written
 * whole (their pointers are rebuilt on load), followed by the program and each table with its names. Modelled on
 * the Citra Wii U port's gx2_shader_cache.cpp (GPL-2.0-or-later). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cafeglsl/CafeGLSLCompiler.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/mem.h>
#include <gx2/shaders.h>
#include "gx.h"

#define MAGIC "KRGXSH01"

static char dir[400];

static uint32_t tag(void)
{
	const char *v = GetGLSLCompilerVersion();
	uint32_t h = 2166136261u;
	for (; v && *v; v++)
		h = (h ^ (uint8_t)*v) * 16777619u;
	return h ^ ((uint32_t)sizeof(GX2VertexShader) << 16) ^ (uint32_t)sizeof(GX2PixelShader);
}

/* ---- writing ---- */
static void put(FILE *f, const void *p, size_t n) { if (n) fwrite(p, 1, n, f); }
static void put_str(FILE *f, const char *s)
{
	uint16_t n = s ? (uint16_t)strlen(s) : 0;
	put(f, &n, 2);
	put(f, s, n);
}

static void put_tables(FILE *f, uint32_t nub, const GX2UniformBlock *ub, uint32_t nuv, const GX2UniformVar *uv,
		       uint32_t niv, const GX2UniformInitialValue *iv, uint32_t nlv, const GX2LoopVar *lv,
		       uint32_t nsv, const GX2SamplerVar *sv)
{
	uint32_t i;
	for (i = 0; i < nub; i++) {
		put_str(f, ub[i].name);
		put(f, &ub[i].offset, 4);
		put(f, &ub[i].size, 4);
	}
	for (i = 0; i < nuv; i++) {
		put_str(f, uv[i].name);
		put(f, &uv[i].type, sizeof(uv[i].type));
		put(f, &uv[i].count, 4);
		put(f, &uv[i].offset, 4);
		put(f, &uv[i].block, 4);
	}
	put(f, iv, niv * sizeof(*iv));
	put(f, lv, nlv * sizeof(*lv));
	for (i = 0; i < nsv; i++) {
		put_str(f, sv[i].name);
		put(f, &sv[i].type, sizeof(sv[i].type));
		put(f, &sv[i].location, 4);
	}
}

static void path_of(char *out, size_t n, uint64_t hash)
{
	snprintf(out, n, "%s/%016llx.gxs", dir, (unsigned long long)hash);
}

static void store(uint64_t hash, const void *vsp, const void *psp)
{
	const GX2VertexShader *vs = vsp;
	const GX2PixelShader *ps = psp;
	char path[460];
	uint32_t t = tag(), i;
	FILE *f;
	if (!dir[0])
		return;
	path_of(path, sizeof(path), hash);
	f = fopen(path, "wb");
	if (!f)
		return;
	put(f, MAGIC, 8);
	put(f, &t, 4);
	put(f, vs, sizeof(*vs));
	put(f, vs->program, vs->size);
	put_tables(f, vs->uniformBlockCount, vs->uniformBlocks, vs->uniformVarCount, vs->uniformVars,
		   vs->initialValueCount, vs->initialValues, vs->loopVarCount, vs->loopVars, vs->samplerVarCount,
		   vs->samplerVars);
	for (i = 0; i < vs->attribVarCount; i++) {
		put_str(f, vs->attribVars[i].name);
		put(f, &vs->attribVars[i].type, sizeof(vs->attribVars[i].type));
		put(f, &vs->attribVars[i].count, 4);
		put(f, &vs->attribVars[i].location, 4);
	}
	put(f, ps, sizeof(*ps));
	put(f, ps->program, ps->size);
	put_tables(f, ps->uniformBlockCount, ps->uniformBlocks, ps->uniformVarCount, ps->uniformVars,
		   ps->initialValueCount, ps->initialValues, ps->loopVarCount, ps->loopVars, ps->samplerVarCount,
		   ps->samplerVars);
	fflush(f);
	fsync(fileno(f));	/* a FAT write is lost at a power-off without it */
	fclose(f);
}

/* ---- reading ---- */
struct rd { const uint8_t *p, *end; int ok; };

static void get(struct rd *r, void *dst, size_t n)
{
	if (!r->ok || (size_t)(r->end - r->p) < n) {
		r->ok = 0;
		if (n)
			memset(dst, 0, n);
		return;
	}
	memcpy(dst, r->p, n);
	r->p += n;
}

static char *get_str(struct rd *r)
{
	uint16_t n = 0;
	char *s;
	get(r, &n, 2);
	s = malloc((size_t)n + 1);
	if (!s) {
		r->ok = 0;
		return NULL;
	}
	get(r, s, n);
	s[r->ok ? n : 0] = 0;
	return s;
}

/* the tables of either shader kind, into freshly allocated arrays (NULL-safe on failure) */
#define GET_TABLES(r, s) do { \
	uint32_t i_; \
	s->uniformBlocks = calloc(s->uniformBlockCount + 1, sizeof(*s->uniformBlocks)); \
	s->uniformVars = calloc(s->uniformVarCount + 1, sizeof(*s->uniformVars)); \
	s->initialValues = calloc(s->initialValueCount + 1, sizeof(*s->initialValues)); \
	s->loopVars = calloc(s->loopVarCount + 1, sizeof(*s->loopVars)); \
	s->samplerVars = calloc(s->samplerVarCount + 1, sizeof(*s->samplerVars)); \
	if (!s->uniformBlocks || !s->uniformVars || !s->initialValues || !s->loopVars || !s->samplerVars) { \
		r->ok = 0; \
		break; \
	} \
	for (i_ = 0; i_ < s->uniformBlockCount && r->ok; i_++) { \
		s->uniformBlocks[i_].name = get_str(r); \
		get(r, &s->uniformBlocks[i_].offset, 4); \
		get(r, &s->uniformBlocks[i_].size, 4); \
	} \
	for (i_ = 0; i_ < s->uniformVarCount && r->ok; i_++) { \
		s->uniformVars[i_].name = get_str(r); \
		get(r, &s->uniformVars[i_].type, sizeof(s->uniformVars[i_].type)); \
		get(r, &s->uniformVars[i_].count, 4); \
		get(r, &s->uniformVars[i_].offset, 4); \
		get(r, &s->uniformVars[i_].block, 4); \
	} \
	get(r, s->initialValues, s->initialValueCount * sizeof(*s->initialValues)); \
	get(r, s->loopVars, s->loopVarCount * sizeof(*s->loopVars)); \
	for (i_ = 0; i_ < s->samplerVarCount && r->ok; i_++) { \
		s->samplerVars[i_].name = get_str(r); \
		get(r, &s->samplerVars[i_].type, sizeof(s->samplerVars[i_].type)); \
		get(r, &s->samplerVars[i_].location, 4); \
	} \
} while (0)

static void free_names(uint32_t n, const char **name0, size_t stride)
{
	uint32_t i;
	for (i = 0; name0 && i < n; i++)
		free((void *)*(const char **)((const uint8_t *)name0 + i * stride));
}

static void release(void *vsp, void *psp)
{
	GX2VertexShader *vs = vsp;
	GX2PixelShader *ps = psp;
	if (vs) {
		if (vs->program)
			MEMFreeToDefaultHeap(vs->program);
		if (vs->uniformBlocks)
			free_names(vs->uniformBlockCount, &vs->uniformBlocks[0].name, sizeof(*vs->uniformBlocks));
		if (vs->uniformVars)
			free_names(vs->uniformVarCount, &vs->uniformVars[0].name, sizeof(*vs->uniformVars));
		if (vs->samplerVars)
			free_names(vs->samplerVarCount, &vs->samplerVars[0].name, sizeof(*vs->samplerVars));
		if (vs->attribVars)
			free_names(vs->attribVarCount, &vs->attribVars[0].name, sizeof(*vs->attribVars));
		free(vs->uniformBlocks);
		free(vs->uniformVars);
		free(vs->initialValues);
		free(vs->loopVars);
		free(vs->samplerVars);
		free(vs->attribVars);
		free(vs);
	}
	if (ps) {
		if (ps->program)
			MEMFreeToDefaultHeap(ps->program);
		if (ps->uniformBlocks)
			free_names(ps->uniformBlockCount, &ps->uniformBlocks[0].name, sizeof(*ps->uniformBlocks));
		if (ps->uniformVars)
			free_names(ps->uniformVarCount, &ps->uniformVars[0].name, sizeof(*ps->uniformVars));
		if (ps->samplerVars)
			free_names(ps->samplerVarCount, &ps->samplerVars[0].name, sizeof(*ps->samplerVars));
		free(ps->uniformBlocks);
		free(ps->uniformVars);
		free(ps->initialValues);
		free(ps->loopVars);
		free(ps->samplerVars);
		free(ps);
	}
}

static int load(uint64_t hash, void *vs_out, void *ps_out)
{
	char path[460], magic[8];
	uint8_t *buf;
	long len;
	uint32_t t = 0, i;
	struct rd r;
	GX2VertexShader *vs = NULL;
	GX2PixelShader *ps = NULL;
	FILE *f;
	if (!dir[0])
		return 0;
	path_of(path, sizeof(path), hash);
	f = fopen(path, "rb");
	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = len > 12 && len < (8 << 20) ? malloc(len) : NULL;
	if (!buf || fread(buf, 1, len, f) != (size_t)len) {
		free(buf);
		fclose(f);
		return 0;
	}
	fclose(f);
	r.p = buf;
	r.end = buf + len;
	r.ok = 1;
	get(&r, magic, 8);
	get(&r, &t, 4);
	if (!r.ok || memcmp(magic, MAGIC, 8) || t != tag()) {
		free(buf);
		return 0;	/* another build's file: compiled again and rewritten */
	}
	vs = calloc(1, sizeof(*vs));
	ps = calloc(1, sizeof(*ps));
	if (!vs || !ps)
		r.ok = 0;
	if (r.ok) {
		get(&r, vs, sizeof(*vs));
		vs->program = NULL;
		vs->uniformBlocks = NULL;
		vs->uniformVars = NULL;
		vs->initialValues = NULL;
		vs->loopVars = NULL;
		vs->samplerVars = NULL;
		vs->attribVars = NULL;
		memset(&vs->gx2rBuffer, 0, sizeof(vs->gx2rBuffer));
		if (!r.ok || !vs->size || vs->size > (4u << 20))
			r.ok = 0;
	}
	if (r.ok) {
		vs->program = MEMAllocFromDefaultHeapEx(vs->size, GX2_SHADER_PROGRAM_ALIGNMENT);
		if (!vs->program)
			r.ok = 0;
		else
			get(&r, vs->program, vs->size);
	}
	if (r.ok) {
		struct rd *rp = &r;
		GET_TABLES(rp, vs);
	}
	if (r.ok) {
		vs->attribVars = calloc(vs->attribVarCount + 1, sizeof(*vs->attribVars));
		if (!vs->attribVars)
			r.ok = 0;
		for (i = 0; r.ok && i < vs->attribVarCount; i++) {
			vs->attribVars[i].name = get_str(&r);
			get(&r, &vs->attribVars[i].type, sizeof(vs->attribVars[i].type));
			get(&r, &vs->attribVars[i].count, 4);
			get(&r, &vs->attribVars[i].location, 4);
		}
	}
	if (r.ok) {
		get(&r, ps, sizeof(*ps));
		ps->program = NULL;
		ps->uniformBlocks = NULL;
		ps->uniformVars = NULL;
		ps->initialValues = NULL;
		ps->loopVars = NULL;
		ps->samplerVars = NULL;
		memset(&ps->gx2rBuffer, 0, sizeof(ps->gx2rBuffer));
		if (!r.ok || !ps->size || ps->size > (4u << 20))
			r.ok = 0;
	}
	if (r.ok) {
		ps->program = MEMAllocFromDefaultHeapEx(ps->size, GX2_SHADER_PROGRAM_ALIGNMENT);
		if (!ps->program)
			r.ok = 0;
		else
			get(&r, ps->program, ps->size);
	}
	if (r.ok) {
		struct rd *rp = &r;
		GET_TABLES(rp, ps);
	}
	free(buf);
	if (!r.ok || r.p != r.end) {
		release(vs, ps);
		return 0;
	}
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, vs->program, vs->size);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, ps->program, ps->size);
	*(GX2VertexShader **)vs_out = vs;
	*(GX2PixelShader **)ps_out = ps;
	return 1;
}

static const gx_shader_cache sd_cache = { load, store, release };

void gx_shader_cache_dir(const char *d)
{
	snprintf(dir, sizeof(dir), "%s", d ? d : "");
	if (dir[0]) {
		mkdir(dir, 0777);	/* exists already: fine */
		gx_set_shader_cache(&sd_cache);
	} else
		gx_set_shader_cache(NULL);
}
