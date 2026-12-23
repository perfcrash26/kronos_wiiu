/* gxcore on desktop GL 4.3 core: the x86 twin of the GX2 back-end (device.h, gx.h, timer.h), run under Mesa in Docker,
 * never shipped. A 1:1 translation of the API (Kronos gx_gl.c); anything more belongs in the shared code or the
 * caller. The caller makes a GL 4.3+ core context current before gxc_device_init (tests: EGL surfaceless). */
#define GL_GLEXT_PROTOTYPES 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include "gxcore/device.h"
#include "gxcore/gx.h"
#include "gxcore/log.h"
#include "gxcore/prelude.h"
#include "gxcore/timer.h"
#include "internal.h"

struct gxc_tex {
	GLuint id, fbo;
	unsigned w, h;
	enum gxc_format fmt;
	unsigned flags;
};

struct gxc_prog {
	GLuint prog;
	int layout;
	char name[32];
};

static GLuint vao, vbo, ubo;
static gxc_prog *cur_prog;
static gxc_tex *cur_target;
static unsigned char *stream;	/* CPU memory: GL copies the vertices at each draw */
static unsigned stream_size = 1 << 20, stream_pos;
static int up;
static gxc_gx_stats st;

const char *gxc_backend_name(void) { return "gl"; }
int gxc_device_ready(void) { return up; }
void gxc_device_bind_context(void) {}
gxc_gx_stats gxc_gx_stats_get(void) { return st; }
void gxc_internal_count_copy(void) { st.copies++; }

void gxc_device_default_state(void)
{
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DITHER);
	glDisable(GL_BLEND);
	glEnable(GL_SCISSOR_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

int gxc_device_init(unsigned flags)
{
	const char *ver = (const char *)glGetString(GL_VERSION);
	(void)flags;
	if (!ver)
		return 0;
	gxc_log("gxc device: GL %s, %s", ver, (const char *)glGetString(GL_RENDERER));
	glGenVertexArrays(1, &vao);
	glBindVertexArray(vao);
	glGenBuffers(1, &vbo);
	glGenBuffers(1, &ubo);
	stream = (unsigned char *)malloc(stream_size);
	gxc_device_default_state();
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	up = stream != NULL;
	return up;
}

void gxc_device_quiesce(void)
{
	glFinish();
}

void gxc_device_shutdown(void)
{
	if (!up)
		return;
	up = 0;
	gxc_internal_shutdown();
	glDeleteBuffers(1, &vbo);
	glDeleteBuffers(1, &ubo);
	glDeleteVertexArrays(1, &vao);
	free(stream);
	stream = NULL;
}

/* ---- timers: GX2 only ---- */
int gxc_gpu_timestamps_available(void) { return 0; }
int gxc_gpu_timer_init(gxc_gpu_timer *t) { t->ts = NULL; return 0; }
void gxc_gpu_timer_free(gxc_gpu_timer *t) { (void)t; }
void gxc_gpu_timer_begin(gxc_gpu_timer *t) { (void)t; }
void gxc_gpu_timer_end(gxc_gpu_timer *t) { (void)t; }
double gxc_gpu_timer_us(gxc_gpu_timer *t) { (void)t; return 0.0; }
gxc_frame_timer *gxc_frame_timer_create(const char *const *names, unsigned n) { (void)names; (void)n; return NULL; }
void gxc_frame_timer_destroy(gxc_frame_timer *ft) { (void)ft; }
void gxc_frame_timer_begin(gxc_frame_timer *ft) { (void)ft; }
void gxc_frame_timer_mark(gxc_frame_timer *ft, unsigned stage) { (void)ft; (void)stage; }
int gxc_frame_timer_add_span(gxc_frame_timer *ft, const char *name, unsigned from, unsigned to) { (void)ft; (void)name; (void)from; (void)to; return -1; }
void gxc_frame_timer_busy_from(gxc_frame_timer *ft, unsigned stage) { (void)ft; (void)stage; }
void gxc_frame_timer_summary_get(gxc_frame_timer *ft, gxc_frame_timer_summary *s) { (void)ft; memset(s, 0, sizeof(*s)); }
void gxc_frame_timer_report(gxc_frame_timer *ft, char *buf, size_t size)
{
	(void)ft;
	if (size)
		snprintf(buf, size, "frames=0 (GL back-end: no GPU timestamps)");
}

/* ---- textures ---- */
gxc_tex *gxc_tex_create(unsigned w, unsigned h, enum gxc_format fmt, unsigned flags)
{
	gxc_tex *t = (gxc_tex *)calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	t->w = w;
	t->h = h;
	t->fmt = fmt;
	t->flags = flags;
	glGenTextures(1, &t->id);
	glBindTexture(GL_TEXTURE_2D, t->id);
	glTexStorage2D(GL_TEXTURE_2D, 1, fmt == GXC_R8 ? GL_R8 : GL_RGBA8, w, h);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	if (flags & GXC_TEX_TARGET) {
		glGenFramebuffers(1, &t->fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->id, 0);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			gxc_log("gxc gl: framebuffer %ux%u incomplete", w, h);
		glBindFramebuffer(GL_FRAMEBUFFER, cur_target ? cur_target->fbo : 0);
	}
	return t;
}

void gxc_tex_destroy(gxc_tex *t)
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

unsigned gxc_tex_width(const gxc_tex *t) { return t->w; }
unsigned gxc_tex_height(const gxc_tex *t) { return t->h; }

void gxc_tex_upload(gxc_tex *t, unsigned x, unsigned y, unsigned w, unsigned h, const void *data, unsigned pitch)
{
	unsigned bpp = t->fmt == GXC_R8 ? 1 : 4;
	if (t->flags & GXC_TEX_TARGET)
		return;
	glBindTexture(GL_TEXTURE_2D, t->id);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(pitch / bpp));
	glTexSubImage2D(GL_TEXTURE_2D, 0, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, t->fmt == GXC_R8 ? GL_RED : GL_RGBA,
			GL_UNSIGNED_BYTE, data);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	st.uploads++;
}

static void bind(unsigned slot, gxc_tex *t, int linear)
{
	if (slot >= GXC_MAX_SAMPLERS)
		return;
	glActiveTexture(GL_TEXTURE0 + slot);
	glBindTexture(GL_TEXTURE_2D, t ? t->id : 0);
	if (t) {
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
	}
}

void gxc_bind_tex(unsigned slot, gxc_tex *t) { bind(slot, t, 0); }
void gxc_bind_tex_linear(unsigned slot, gxc_tex *t) { bind(slot, t, 1); }

/* ---- targets ---- */
void gxc_set_target(gxc_tex *rt)
{
	cur_target = rt;
	glBindFramebuffer(GL_FRAMEBUFFER, rt->fbo);
	glViewport(0, 0, (GLsizei)rt->w, (GLsizei)rt->h);
	glScissor(0, 0, (GLsizei)rt->w, (GLsizei)rt->h);
}

void gxc_viewport(int x, int y, int w, int h) { glViewport(x, y, w, h); }
void gxc_scissor(int x, int y, int w, int h) { glScissor(x, y, w, h); }

void gxc_clear(float r, float g, float b, float a)
{
	glDisable(GL_SCISSOR_TEST);
	glClearColor(r, g, b, a);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
}

void gxc_blend(enum gxc_blend mode)
{
	switch (mode) {
	case GXC_BLEND_NONE:
		glDisable(GL_BLEND);
		return;
	case GXC_BLEND_ALPHA:
		glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		break;
	case GXC_BLEND_ADD:
		glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
		break;
	case GXC_BLEND_HALF:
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
	const char *parts[2] = { gxc_prelude(), src };
	GLuint s = glCreateShader(type);
	GLint ok = 0;
	glShaderSource(s, 2, parts, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[2048];
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		gxc_log("gxc program %s: %s shader: %s", name, type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
		glDeleteShader(s);
		return 0;
	}
	return s;
}

gxc_prog *gxc_prog_create(const gxc_prog_desc *d)
{
	const char *name = d->name ? d->name : "";
	GLuint v, f;
	GLint ok = 0;
	gxc_prog *p;
	unsigned i;
	if (!d->vs || !d->fs) {
		gxc_log("gxc program %s: the GL back-end needs GLSL text", name);
		return NULL;
	}
	v = compile(GL_VERTEX_SHADER, d->vs, name);
	f = v ? compile(GL_FRAGMENT_SHADER, d->fs, name) : 0;
	if (!f) {
		if (v)
			glDeleteShader(v);
		return NULL;
	}
	p = (gxc_prog *)calloc(1, sizeof(*p));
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
		gxc_log("gxc program %s: link: %s", name, log);
		glDeleteProgram(p->prog);
		free(p);
		return NULL;
	}
	p->layout = d->layout;
	snprintf(p->name, sizeof(p->name), "%s", name);
	/* slots by name (the binding qualifiers say the same; this keeps both back-ends on one rule) */
	glUseProgram(p->prog);
	for (i = 0; d->samplers && d->samplers[i] && i < GXC_MAX_SAMPLERS; i++) {
		GLint loc = glGetUniformLocation(p->prog, d->samplers[i]);
		if (loc >= 0)
			glUniform1i(loc, (GLint)i);
	}
	i = glGetUniformBlockIndex(p->prog, "gx_ublock");
	if (i != GL_INVALID_INDEX)
		glUniformBlockBinding(p->prog, i, 0);
	glUseProgram(cur_prog ? cur_prog->prog : 0);
	gxc_log("gxc program %s: compiled (GL)", p->name);
	return p;
}

void gxc_prog_destroy(gxc_prog *p)
{
	if (!p)
		return;
	if (cur_prog == p)
		cur_prog = NULL;
	glDeleteProgram(p->prog);
	free(p);
}

const char *gxc_prog_name(const gxc_prog *p) { return p->name; }

void gxc_use(gxc_prog *p)
{
	const gxc_attr *a;
	unsigned n, i, stride;
	cur_prog = p;
	glUseProgram(p ? p->prog : 0);
	if (!p)
		return;
	n = gxc_layout_attrs(p->layout, &a);
	stride = gxc_layout_stride(p->layout);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	for (i = 0; i < GXC_MAX_ATTRS; i++)
		glDisableVertexAttribArray(i);
	for (i = 0; i < n; i++) {
		glEnableVertexAttribArray(i);
		if (a[i].type == GXC_ATTR_UNORM8)
			glVertexAttribPointer(i, 4, GL_UNSIGNED_BYTE, GL_TRUE, (GLsizei)stride, (const void *)(uintptr_t)a[i].offset);
		else
			glVertexAttribPointer(i, a[i].components, GL_FLOAT, GL_FALSE, (GLsizei)stride, (const void *)(uintptr_t)a[i].offset);
	}
}

void gxc_uniforms(const void *data, unsigned size)
{
	glBindBuffer(GL_UNIFORM_BUFFER, ubo);
	glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)((size + 15) & ~15u), NULL, GL_STREAM_DRAW);
	glBufferSubData(GL_UNIFORM_BUFFER, 0, size, data);
	glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);
}

/* ---- vertices ---- */
void *gxc_vtx_alloc(unsigned bytes)
{
	void *p;
	bytes = (bytes + 63) & ~63u;
	if (!stream || bytes > stream_size)
		return NULL;
	if (stream_pos + bytes > stream_size)
		stream_pos = 0;
	p = stream + stream_pos;
	stream_pos += bytes;
	return p;
}

void gxc_draw_triangles(const void *vtx, unsigned count)
{
	if (!cur_prog || !vtx)
		return;
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)count * gxc_layout_stride(cur_prog->layout), vtx, GL_STREAM_DRAW);
	glDrawArrays(GL_TRIANGLES, 0, (GLsizei)count);
	st.draws++;
}

/* ---- read-back, present ---- */
int gxc_readback(gxc_tex *rt, void *dst, unsigned pitch)
{
	unsigned bpp = rt->fmt == GXC_R8 ? 1 : 4;
	if (!rt->fbo)
		return 0;
	glBindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
	glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)(pitch / bpp));
	glReadPixels(0, 0, (GLsizei)rt->w, (GLsizei)rt->h, rt->fmt == GXC_R8 ? GL_RED : GL_RGBA, GL_UNSIGNED_BYTE, dst);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, cur_target ? cur_target->fbo : 0);
	st.readbacks++;
	return glGetError() == GL_NO_ERROR;
}

void gxc_present_set_scale(enum gxc_present_scale s) { (void)s; }
void gxc_present_set_display_size(unsigned w, unsigned h) { (void)w; (void)h; }
void gxc_present_set_tv(enum gxc_present_tv tv) { (void)tv; }
gxc_tex *gxc_present_screen(enum gxc_screen s) { (void)s; return NULL; }
int gxc_present(gxc_tex *rt) { (void)rt; glFlush(); st.presents++; return GXC_PRESENT_DONE; }
int gxc_present_try(gxc_tex *rt) { return gxc_present(rt); }
int gxc_present_pending(void) { return 0; }
void gxc_present_marks(struct gxc_frame_timer *ft, unsigned before_copy, unsigned before_swap, unsigned after_swap) { (void)ft; (void)before_copy; (void)before_swap; (void)after_swap; }

static gxc_prog *copy_prog;
gxc_prog *gxc_internal_copy_prog(void)
{
	if (!copy_prog) {
		static const char *const samplers[] = { "u_src", NULL };
		gxc_prog_desc d;
		memset(&d, 0, sizeof(d));
		d.name = "gxc_copy";
		d.vs = gxc_shader_copy_vs;
		d.fs = gxc_shader_copy_fs;
		d.layout = GXC_VL_P2;
		d.samplers = samplers;
		copy_prog = gxc_prog_create(&d);
	}
	return copy_prog;
}

void gxc_internal_shutdown(void)
{
	if (copy_prog)
		gxc_prog_destroy(copy_prog);
	copy_prog = NULL;
}
