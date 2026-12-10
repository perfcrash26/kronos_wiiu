/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gx on desktop GL 4.3 core (x86 test mirror of gx_gx2.c, run under Mesa llvmpipe in Docker; never shipped).
 * A 1:1 translation of the API; anything more belongs in gx_common.c or the caller (gx.h, design 9.12).
 * The caller makes a GL 4.3+ core context current before gx_init (gxtest: EGL surfaceless). */
#define GL_GLEXT_PROTOTYPES 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include "gx.h"

struct gx_tex {
	GLuint id, fbo;
	unsigned w, h;
	enum gx_format fmt;
	unsigned flags;
};

struct gx_prog {
	GLuint prog;
	enum gx_layout layout;
	uint64_t hash;
	char name[32];
};

static GLuint vao, vbo, ubo;
static gx_prog *cur_prog;
static gx_tex *cur_target;
/* the vertex stream: CPU memory, uploaded at each draw (GL copies it then) */
static unsigned char *stream;
static unsigned stream_size = 1 << 20, stream_pos;

const char *gx_backend_name(void)
{
	return "gl";
}

int gx_init(void)
{
	const char *ver = (const char *)glGetString(GL_VERSION);
	if (!ver)
		return 0;
	gx_log("gx: GL %s, %s", ver, (const char *)glGetString(GL_RENDERER));
	glGenVertexArrays(1, &vao);
	glBindVertexArray(vao);
	glGenBuffers(1, &vbo);
	glGenBuffers(1, &ubo);
	stream = malloc(stream_size);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DITHER);
	glEnable(GL_SCISSOR_TEST);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	return stream != NULL;
}

/* GPU timestamps: GX2 only */
void gx_ts_enable(int on) { (void)on; }
void gx_set_tex_invalidate(int mode) { (void)mode; }
unsigned gx_stream_wraps(void) { return 0; }
void gx_ts_frame(void) {}
void gx_ts_mark(int id) { (void)id; }
void gx_ts_report(char *buf, unsigned size) { if (size) buf[0] = 0; }

void gx_quiesce(void)
{
	glFinish();
}

void gx_shutdown(void)
{
	gx_common_shutdown();
	glDeleteBuffers(1, &vbo);
	glDeleteBuffers(1, &ubo);
	glDeleteVertexArrays(1, &vao);
	free(stream);
	stream = NULL;
}

/* ---- textures ---- */
gx_tex *gx_tex_create(unsigned w, unsigned h, enum gx_format fmt, unsigned flags)
{
	gx_tex *t = calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	t->w = w;
	t->h = h;
	t->fmt = fmt;
	t->flags = flags;
	glGenTextures(1, &t->id);
	glBindTexture(GL_TEXTURE_2D, t->id);
	glTexStorage2D(GL_TEXTURE_2D, 1, fmt == GX_R8 ? GL_R8 : GL_RGBA8, w, h);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	if (flags & GX_TEX_TARGET) {
		glGenFramebuffers(1, &t->fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->id, 0);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			gx_log("gx: framebuffer %ux%u incomplete", w, h);
		glBindFramebuffer(GL_FRAMEBUFFER, cur_target ? cur_target->fbo : 0);
	}
	return t;
}

void gx_tex_destroy(gx_tex *t)
{
	if (!t)
		return;
	if (cur_target == t)
		cur_target = NULL;
	if (t->fbo)
		glDeleteFramebuffers(1, &t->fbo);
	glDeleteTextures(1, &t->id);
	free(t);
}

unsigned gx_tex_width(const gx_tex *t) { return t->w; }
unsigned gx_tex_height(const gx_tex *t) { return t->h; }

void gx_tex_upload(gx_tex *t, unsigned x, unsigned y, unsigned w, unsigned h, const void *data, unsigned pitch)
{
	unsigned bpp = t->fmt == GX_R8 ? 1 : 4;
	if (t->flags & GX_TEX_TARGET)
		return;
	glBindTexture(GL_TEXTURE_2D, t->id);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch / bpp);
	glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, t->fmt == GX_R8 ? GL_RED : GL_RGBA, GL_UNSIGNED_BYTE, data);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}

void gx_bind_tex(unsigned slot, gx_tex *t)
{
	if (slot >= GX_MAX_SAMPLERS)
		return;
	glActiveTexture(GL_TEXTURE0 + slot);
	glBindTexture(GL_TEXTURE_2D, t ? t->id : 0);
}

/* ---- render targets ---- */
void gx_set_target(gx_tex *rt)
{
	cur_target = rt;
	glBindFramebuffer(GL_FRAMEBUFFER, rt->fbo);
	glViewport(0, 0, rt->w, rt->h);
	glScissor(0, 0, rt->w, rt->h);
}

void gx_viewport(int x, int y, int w, int h)
{
	glViewport(x, y, w, h);
}

void gx_scissor(int x, int y, int w, int h)
{
	glScissor(x, y, w, h);
}

void gx_clear(float r, float g, float b, float a)
{
	glDisable(GL_SCISSOR_TEST);
	glClearColor(r, g, b, a);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
}

void gx_blend(enum gx_blend mode)
{
	switch (mode) {
	case GX_BLEND_NONE:
		glDisable(GL_BLEND);
		return;
	case GX_BLEND_ALPHA:
		glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		break;
	case GX_BLEND_ADD:
		glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
		break;
	case GX_BLEND_HALF:
		glBlendColor(0.0f, 0.0f, 0.0f, 0.5f);
		glBlendFuncSeparate(GL_CONSTANT_ALPHA, GL_CONSTANT_ALPHA, GL_CONSTANT_ALPHA, GL_CONSTANT_ALPHA);
		break;
	}
	glBlendEquation(GL_FUNC_ADD);
	glEnable(GL_BLEND);
}

/* ---- programs ---- */
static GLuint compile(GLenum type, const char *src, const char *name)
{
	const char *parts[2] = { gx_prelude(), src };
	GLuint s = glCreateShader(type);
	GLint ok = 0;
	glShaderSource(s, 2, parts, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[2048];
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		gx_log("gx: %s %s shader: %s", name, type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
		glDeleteShader(s);
		return 0;
	}
	return s;
}

gx_prog *gx_prog_create(const char *name, const char *vs, const char *fs, enum gx_layout layout,
			const char *const *samplers)
{
	GLuint v = compile(GL_VERTEX_SHADER, vs, name), f = v ? compile(GL_FRAGMENT_SHADER, fs, name) : 0;
	GLint ok = 0;
	gx_prog *p;
	unsigned i;
	if (!f) {
		if (v)
			glDeleteShader(v);
		return NULL;
	}
	p = calloc(1, sizeof(*p));
	p->prog = glCreateProgram();
	glAttachShader(p->prog, v);
	glAttachShader(p->prog, f);
	glLinkProgram(p->prog);
	glDeleteShader(v);
	glDeleteShader(f);
	glGetProgramiv(p->prog, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[2048];
		glGetProgramInfoLog(p->prog, sizeof(log), NULL, log);
		gx_log("gx: %s link: %s", name, log);
		glDeleteProgram(p->prog);
		free(p);
		return NULL;
	}
	p->layout = layout;
	p->hash = gx_hash_sources(vs, fs);
	snprintf(p->name, sizeof(p->name), "%s", name);
	/* slots by name (the GLSL binding qualifiers say the same; this keeps both back-ends on one rule) */
	glUseProgram(p->prog);
	for (i = 0; samplers && samplers[i] && i < GX_MAX_SAMPLERS; i++) {
		GLint loc = glGetUniformLocation(p->prog, samplers[i]);
		if (loc >= 0)
			glUniform1i(loc, (GLint)i);
	}
	i = glGetUniformBlockIndex(p->prog, "gx_ublock");
	if (i != GL_INVALID_INDEX)
		glUniformBlockBinding(p->prog, i, 0);
	glUseProgram(cur_prog ? cur_prog->prog : 0);
	gx_log("gx: program %s compiled (hash %016llx)", p->name, (unsigned long long)p->hash);
	return p;
}

void gx_prog_destroy(gx_prog *p)
{
	if (!p)
		return;
	if (cur_prog == p)
		cur_prog = NULL;
	glDeleteProgram(p->prog);
	free(p);
}

uint64_t gx_prog_hash(const gx_prog *p)
{
	return p->hash;
}

void gx_set_shader_cache(const gx_shader_cache *c)
{
	(void)c;	/* GL compiles are fast; the hook is for the GX2 SD cache */
}

void gx_use(gx_prog *p)
{
	const struct gx_layout_attr *a;
	unsigned n, i, stride;
	cur_prog = p;
	glUseProgram(p ? p->prog : 0);
	if (!p)
		return;
	n = gx_layout_attrs(p->layout, &a);
	stride = gx_layout_stride(p->layout);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	for (i = 0; i < 8; i++)
		glDisableVertexAttribArray(i);
	for (i = 0; i < n; i++) {
		glEnableVertexAttribArray(i);
		glVertexAttribPointer(i, a[i].components, GL_FLOAT, GL_FALSE, stride, (const void *)(uintptr_t)a[i].offset);
	}
}

void gx_uniforms(const void *data, unsigned size)
{
	glBindBuffer(GL_UNIFORM_BUFFER, ubo);
	glBufferData(GL_UNIFORM_BUFFER, size, data, GL_STREAM_DRAW);
	glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);
}

/* ---- vertices ---- */
void *gx_vtx_alloc(unsigned bytes)
{
	void *p;
	bytes = (bytes + 63) & ~63u;
	if (stream_pos + bytes > stream_size)
		stream_pos = 0;
	p = stream + stream_pos;
	stream_pos += bytes;
	return p;
}

void gx_draw_triangles(const void *vtx, unsigned count)
{
	if (!cur_prog)
		return;
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)count * gx_layout_stride(cur_prog->layout), vtx, GL_STREAM_DRAW);
	glDrawArrays(GL_TRIANGLES, 0, count);
}

/* ---- read-back, present ---- */
int gx_readback(gx_tex *rt, void *dst, unsigned pitch)
{
	unsigned bpp = rt->fmt == GX_R8 ? 1 : 4;
	if (!rt->fbo)
		return 0;
	glBindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
	glPixelStorei(GL_PACK_ROW_LENGTH, pitch / bpp);
	glReadPixels(0, 0, rt->w, rt->h, rt->fmt == GX_R8 ? GL_RED : GL_RGBA, GL_UNSIGNED_BYTE, dst);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, cur_target ? cur_target->fbo : 0);
	return glGetError() == GL_NO_ERROR;
}

void gx_present(gx_tex *rt)
{
	(void)rt;
	glFlush();
}
