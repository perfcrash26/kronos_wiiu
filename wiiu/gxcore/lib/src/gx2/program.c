/* gxcore GX2 programs (gx2.h, I4): offline .gsh groups or the run-time compiler, name lookups, fetch shaders from a
 * layout table. From Kronos gx_gx2.c (gx_prog_create, build_fetch) and the PSP native renderer (lookups, the vertex
 * pulling dummy attribute). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/shaders.h>
#include <whb/gfx.h>
#include "gxcore/gx2.h"
#include "gxcore/log.h"
#ifdef GXC_RUNTIME_COMPILER
#include <cafeglsl/CafeGLSLCompiler.h>
#endif

uint32_t gxc_gx2_attrib_default_mask(GX2AttribFormat f)
{
	/* destination selects: missing components read 0, w reads 1 */
	switch (f) {
	case GX2_ATTRIB_FORMAT_FLOAT_32:
	case GX2_ATTRIB_FORMAT_UNORM_8:
		return 0x00040405;
	case GX2_ATTRIB_FORMAT_FLOAT_32_32:
	case GX2_ATTRIB_FORMAT_UNORM_8_8:
		return 0x00010405;
	case GX2_ATTRIB_FORMAT_FLOAT_32_32_32:
		return 0x00010205;
	default:
		return 0x00010203;
	}
}

int gxc_gx2_program_load_gsh(gxc_gx2_program *p, const char *name, const void *gsh, uint32_t index, GX2ShaderMode mode)
{
	WHBGfxShaderGroup *g;
	memset(p, 0, sizeof(*p));
	snprintf(p->name, sizeof(p->name), "%s", name ? name : "");
	g = (WHBGfxShaderGroup *)calloc(1, sizeof(*g));
	if (!g || !gsh || !WHBGfxLoadGFDShaderGroup(g, index, gsh)) {
		gxc_log("gxc program %s: cannot load .gsh group %u", p->name, (unsigned)index);
		free(g);
		return 0;
	}
	p->group = g;
	p->vs = g->vertexShader;
	p->ps = g->pixelShader;
	p->mode = mode;
	return 1;
}

int gxc_gx2_runtime_compiler_available(void)
{
#ifdef GXC_RUNTIME_COMPILER
	return 1;
#else
	return 0;
#endif
}

int gxc_gx2_program_compile(gxc_gx2_program *p, const char *name, const char *vs, const char *fs, GX2ShaderMode mode)
{
	memset(p, 0, sizeof(*p));
	snprintf(p->name, sizeof(p->name), "%s", name ? name : "");
#ifdef GXC_RUNTIME_COMPILER
	{
		static int inited;
		static char info[4096];
		GX2ShaderMode got;
		if (!inited) {
			InitGLSLCompiler();
			inited = 1;
		}
		info[0] = 0;
		got = CompileShaderPair(vs, fs, mode == GX2_SHADER_MODE_UNIFORM_REGISTER ? GLSL_COMPILE_REGISTER : GLSL_COMPILE_BLOCK,
					&p->vs, &p->ps, info, sizeof(info), GLSL_COMPILER_FLAG_NONE);
		if (got == GLSL_SHADER_MODE_ERROR) {
			gxc_log("gxc program %s: CafeGLSL failed: %s", p->name, info);
			return 0;
		}
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p->vs->program, p->vs->size);
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p->ps->program, p->ps->size);
		p->mode = got;
		p->compiled = 1;
		return 1;
	}
#else
	(void)vs;
	(void)fs;
	(void)mode;
	gxc_log("gxc program %s: no .gsh and no run-time compiler in this build (GXCORE_RUNTIME_COMPILER)", p->name);
	return 0;
#endif
}

int gxc_gx2_attrib_location(const gxc_gx2_program *p, const char *name)
{
	uint32_t i;
	for (i = 0; p->vs && i < p->vs->attribVarCount; i++)
		if (!strcmp(p->vs->attribVars[i].name, name))
			return (int)p->vs->attribVars[i].location;
	return -1;
}

static void *dummy_attribs;

void gxc_gx2_bind_dummy_attribs(uint32_t buffer)
{
	if (!dummy_attribs) {
		dummy_attribs = MEMAllocFromDefaultHeapEx(64, 256);
		if (!dummy_attribs)
			return;
		memset(dummy_attribs, 0, 64);
		DCFlushRange(dummy_attribs, 64);
	}
	GX2SetAttribBuffer(buffer, 64, 0, dummy_attribs);
}

int gxc_gx2_program_build_fetch(gxc_gx2_program *p, const gxc_gx2_attr *a, unsigned n)
{
	GX2AttribStream st[16];
	unsigned i, k = 0;
	uint32_t size;
	for (i = 0; i < n && k < 16; i++) {
		int loc = gxc_gx2_attrib_location(p, a[i].name);
		if (loc < 0)
			continue;	/* dropped by the compiler */
		memset(&st[k], 0, sizeof(st[k]));
		st[k].location = (uint32_t)loc;
		st[k].buffer = a[i].buffer;
		st[k].offset = a[i].offset;
		st[k].format = a[i].format;
		st[k].type = a[i].per_instance ? GX2_ATTRIB_INDEX_PER_INSTANCE : GX2_ATTRIB_INDEX_PER_VERTEX;
		st[k].aluDivisor = a[i].per_instance ? 1 : 0;
		st[k].mask = a[i].mask ? a[i].mask : gxc_gx2_attrib_default_mask(a[i].format);
		st[k].endianSwap = a[i].swap;
		k++;
	}
	if (!k) {	/* Cemu's fetch-shader decompiler crashes on a fetch shader with no attribute: one dummy (zeros, stride 0) */
		memset(&st[0], 0, sizeof(st[0]));
		st[0].location = p->vs && p->vs->attribVarCount ? p->vs->attribVars[0].location : 0;
		st[0].format = GX2_ATTRIB_FORMAT_UNORM_8_8_8_8;
		st[0].type = GX2_ATTRIB_INDEX_PER_VERTEX;
		st[0].mask = gxc_gx2_attrib_default_mask(GX2_ATTRIB_FORMAT_UNORM_8_8_8_8);
		st[0].endianSwap = GX2_ENDIAN_SWAP_NONE;
		k = 1;
	}
	size = GX2CalcFetchShaderSizeEx(k, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
	if (p->fetch_mem)
		MEMFreeToDefaultHeap(p->fetch_mem);
	p->fetch_mem = MEMAllocFromDefaultHeapEx(size, GX2_SHADER_PROGRAM_ALIGNMENT);
	if (!p->fetch_mem)
		return 0;
	GX2InitFetchShaderEx(&p->fetch, (uint8_t *)p->fetch_mem, k, st, GX2_FETCH_SHADER_TESSELLATION_NONE,
			     GX2_TESSELLATION_MODE_DISCRETE);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p->fetch_mem, size);
	return 1;
}

void gxc_gx2_program_use(const gxc_gx2_program *p)
{
	GX2SetShaderMode(p->mode);
	GX2SetFetchShader(&p->fetch);
	GX2SetVertexShader(p->vs);
	GX2SetPixelShader(p->ps);
}

void gxc_gx2_program_free(gxc_gx2_program *p)
{
	GX2DrawDone();	/* the GPU may still use it */
	if (p->compiled) {
#ifdef GXC_RUNTIME_COMPILER
		FreeShaders(p->vs, p->ps);
#endif
	} else if (p->group) {
		WHBGfxFreeShaderGroup((WHBGfxShaderGroup *)p->group);
	}
	free(p->group);
	if (p->fetch_mem)
		MEMFreeToDefaultHeap(p->fetch_mem);
	memset(p, 0, sizeof(*p));
}

int gxc_gx2_uniform_offset(const gxc_gx2_program *p, enum gxc_stage s, const char *name)
{
	GX2UniformVar *u = s == GXC_VS ? (p->vs ? GX2GetVertexUniformVar(p->vs, name) : NULL)
				       : (p->ps ? GX2GetPixelUniformVar(p->ps, name) : NULL);
	return u ? (int)u->offset : -1;
}

int gxc_gx2_block_location(const gxc_gx2_program *p, enum gxc_stage s, const char *name)
{
	uint32_t n = s == GXC_VS ? (p->vs ? p->vs->uniformBlockCount : 0) : (p->ps ? p->ps->uniformBlockCount : 0), i;
	const GX2UniformBlock *b = s == GXC_VS ? (p->vs ? p->vs->uniformBlocks : NULL) : (p->ps ? p->ps->uniformBlocks : NULL);
	for (i = 0; i < n; i++)
		if (!strcmp(b[i].name, name))
			return (int)b[i].offset;
	return -1;
}

int gxc_gx2_sampler_location(const gxc_gx2_program *p, enum gxc_stage s, const char *name)
{
	uint32_t n = s == GXC_VS ? (p->vs ? p->vs->samplerVarCount : 0) : (p->ps ? p->ps->samplerVarCount : 0), i;
	const GX2SamplerVar *v = s == GXC_VS ? (p->vs ? p->vs->samplerVars : NULL) : (p->ps ? p->ps->samplerVars : NULL);
	for (i = 0; i < n; i++)
		if (!strcmp(v[i].name, name))
			return (int)v[i].location;
	return -1;
}

void gxc_gx2_set_uniform(enum gxc_stage s, int off, const float *v, uint32_t vec4s)
{
	if (off < 0)
		return;
	if (s == GXC_VS)
		GX2SetVertexUniformReg((uint32_t)off, 4 * vec4s, (const void *)v);
	else
		GX2SetPixelUniformReg((uint32_t)off, 4 * vec4s, (const void *)v);
}
