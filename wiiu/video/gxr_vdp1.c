/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_vdp1: VDP1 on the GPU, render thread (wiiu/DESIGN-WiiU.md).
 *
 * GPU copies, written only by draws: VDP1 RAM in an RGBA8 target of 1024 x 128 texels (one 4 KB page per row, Saturn
 * byte order, the same row upload as VDP2 RAM), and the two framebuffers (RGBA8 1024 x 512, texel = 0, 0, code >> 8,
 * code & 0xFF: the raw 16-bit pixel codes Kronos keeps; the compositor resolves sprite types, priority and colour
 * calculation). A CPU shadow of VDP1 RAM serves the end-code tables.
 *
 * Commands as Kronos's compute renderer sees them (KR vdp1_compute.c vdp1_add / drawQuad / drawLine, programs in
 * vdp1_prog_compute.h): sprites and polygons cover their bounding box (clipped to the system clip) and the fragment
 * shader decides per pixel: axis-aligned rectangles (normal and scaled sprites) with Kronos's exact texel mapping
 * (u = (k + 0.5) / (L + 1) along each line), other quads by inverse bilinear mapping plus Kronos's line test on the four
 * edges; lines and polyline segments by Kronos's isOnLine test. Texels decoded from VDP1 RAM in the shader (colour
 * modes 0-5, SPD, end codes, flips), then the colour calculation on the code (replace, shadow, half-luminance,
 * half-transparency, Gouraud and combinations, MSB on), mesh, user and system clip, 8-bit framebuffer. Commands that
 * read the destination (MSB on, shadow, half-transparency) first copy their box into a second texture (one copy per
 * command: a later step could group them). Up to 64 other commands share one draw (per-command values in the uniform block, the
 * command index in the vertex).
 *
 * Kronos behaviours kept: a command whose clipped top-left corner sits on the system clip's right or bottom edge is not
 * drawn; end codes end a texture row at its third end code; colour-calculation mode 5 draws nothing; an RGB dot with
 * MSB 0 is transparent unless SPD; shadow / half-transparency on a non-RGB destination write the sprite's colour. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core.h"
#include "vdp1.h"
#include "gxr_int.h"
#include "vdp_rec.h"

#define FB_W 1024
#define FB_H 512
#define BATCH 64	/* commands (line segments count one each) per draw */
#define CV 10		/* vec4 per command in the uniform block */
#define UB_END 4	/* floats: u_size, then u_end[64] (256 floats), then u_cmd */
#define UB_CMD (4 + 256)

struct gxr_vdp1_stats gxr_vdp1_stats;

static gx_prog *p_draw, *p_fill;
static gx_tex *t_ram, *t_fb[2], *t_dst;
static uint8_t ram[0x80000];		/* VDP1 RAM shadow, Saturn byte order */
static uint32_t page_gen[128], gen_now;

/* ---- shaders ---- */
#define UB_DRAW "layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_end[64]; vec4 u_cmd[640]; };\n"
#define UB_FILL "layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_val; vec4 u_row[128]; };\n"

/* vertex: pixel position, (command slot in the batch, Kronos line index or -1 for a whole box), line end points L, R */
static const char vs_draw[] =
	"layout(location = 0) in vec2 a_pos;\n"
	"layout(location = 1) in vec2 a_uv;\n"
	"layout(location = 2) in vec4 a_col;\n" UB_DRAW
	"out vec2 v_ci;\n"
	"out vec4 v_lr;\n"
	"void main() { v_ci = a_uv; v_lr = a_col; gl_Position = gx_position(a_pos, u_size.xy); }\n";

/* u_cmd[10 i + k]: 0 (A, B), 1 (C, D), 2 (CMDPMOD, CMDCOLR, CMDSRCA, CMDSIZE), 3 (kind 0 textured quad / 1 polygon /
 * 2 line A-B, flip, flags: 1 8-bit framebuffer, 2 reads the destination, 4 end table, 8 Kronos's antialiased line test,
 * colour mode: 0-7 CMDPMOD CC, 8 MSB on), 4 user clip x1 y1 x2 y2, 5 (system clip x2, y2), 6 (lines of the quad,
 * axis-aligned rectangle, points on A-D, points on B-C), 7-9 Gouraud A, B, C, D (r g b each, 31 x Kronos's c / 31 - 0.5 = c - 15.5: exact).
 * A quad that is not an axis-aligned rectangle is drawn as Kronos's drawQuad does: one line per Bresenham step of
 * its longer side edge, from the A-D point to the B-C point, each a band primitive around the line whose fragments run
 * Kronos's isOnLine test (and onChangeAliased for distorted sprites / polygons); lines are drawn in index order and an
 * invalid dot (transparent, end code, mesh, clip) is discarded, so a pixel keeps the last line that drew it, as
 * Kronos's per-pixel search from the last line. Texel v = (line + 0.5) / lines, u = the line's dp; Gouraud from the
 * line's A-D / B-C fractions. */
static const char fs_draw[] =
	UB_DRAW
	"layout(binding = 0) uniform sampler2D u_ram;\n"
	"layout(binding = 1) uniform sampler2D u_dst;\n"
	"in vec2 v_ci;\n"
	"in vec4 v_lr;\n"
	"layout(location = 0) out vec4 o_color;\n"
	"vec4 ram_texel(float a) {\n"
	"    float t = floor(mod(a, 524288.0) * 0.25);\n"
	"    return texelFetch(u_ram, ivec2(int(mod(t, 1024.0)), int(floor(t / 1024.0))), 0);\n"
	"}\n"
	"float ram_byte(float a) {\n"
	"    vec4 v = ram_texel(a);\n"
	"    float c = mod(a, 4.0);\n"
	"    return gx_byte(c < 0.5 ? v.r : (c < 1.5 ? v.g : (c < 2.5 ? v.b : v.a)));\n"
	"}\n"
	"float ram_word(float a) {\n"
	"    vec4 v = ram_texel(a);\n"
	"    vec2 hl = mod(a, 4.0) < 1.0 ? v.rg : v.ba;\n"
	"    return gx_byte(hl.x) * 256.0 + gx_byte(hl.y);\n"
	"}\n"
	/* exact integer arithmetic for everything that picks a dot or a texel (Latte divides by a reciprocal, so a float
	   quotient that should land on an integer can land just below it; Mesa and Kronos-GL divide exactly): */
	/* floor(n / d) for integers 0 <= n < 2^24, d > 0 */
	"float idiv(float n, float d) {\n"
	"    float q = floor(gx_div(n, d));\n"
	"    if (q * d > n) q -= 1.0;\n"
	"    if ((q + 1.0) * d <= n) q += 1.0;\n"
	"    return q;\n"
	"}\n"
	/* Kronos isOnLine's test floor(|q.x - p0.x| * slope + 0.5) == |q.y - p0.y| as round-half-up of |dx_q * dy| / |dx| */
	"bool onl(vec2 q, vec2 p0, vec2 p1) {\n"
	"    float dx = abs(p1.x - p0.x), m = abs((q.x - p0.x) * (p1.y - p0.y));\n"
	"    if (m > 4194304.0)\n"	/* beyond exact float integers: Kronos's float form */
	"        return floor(abs((q.x - p0.x) * gx_div(p1.y - p0.y, p1.x - p0.x)) + 0.5) == abs(q.y - p0.y);\n"
	"    return idiv(2.0 * m + dx, 2.0 * dx) == abs(q.y - p0.y);\n"
	"}\n"
	/* Kronos isOnLine (vdp1_draw_poly_test): (n, d) with its dp = (k + 0.5) / (L + 1) = n / d, or (-1, 1) off the
	   segment */
	"vec2 online(vec2 P, vec2 A, vec2 B) {\n"
	"    if (P.x < min(A.x, B.x) || P.x > max(A.x, B.x) || P.y < min(A.y, B.y) || P.y > max(A.y, B.y)) return vec2(-1.0, 1.0);\n"
	"    vec2 d = B - A;\n"
	"    bool xm = abs(d.x) >= abs(d.y);\n"
	"    vec2 p0 = xm ? A : A.yx;\n"
	"    vec2 p1 = xm ? B : B.yx;\n"
	"    vec2 pn = xm ? P : P.yx;\n"
	"    float ax = p1.x >= p0.x ? 1.0 : -1.0;\n"
	"    if (p1.x != p0.x && !onl(pn, p0, p1)) return vec2(-1.0, 1.0);\n"
	"    return vec2(abs(2.0 * (pn.x - p0.x) + ax), abs(2.0 * (p1.x - p0.x + ax)));\n"
	"}\n"
	/* Kronos onChangeAliased (distorted sprites / polygons): a dot next to a step of the line, both of whose
	   neighbours towards the line are on it; (n, d) of its dp, or (-1, 1) */
	"vec2 online_aa(vec2 P, vec2 A, vec2 B) {\n"
	"    if (P.x < min(A.x, B.x) || P.x > max(A.x, B.x) || P.y < min(A.y, B.y) || P.y > max(A.y, B.y)) return vec2(-1.0, 1.0);\n"
	"    vec2 d = B - A;\n"
	"    bool xm = abs(d.x) >= abs(d.y);\n"
	"    vec2 p0 = xm ? A : A.yx;\n"
	"    vec2 p1 = xm ? B : B.yx;\n"
	"    vec2 pn = xm ? P : P.yx;\n"
	"    if (p1.x == p0.x) return vec2(-1.0, 1.0);\n"
	"    float ax = p1.x >= p0.x ? 1.0 : -1.0, ay = p1.y >= p0.y ? 1.0 : -1.0;\n"
	"    bool t = (ax == ay) != xm;\n"
	"    vec2 q1 = pn + vec2(t ? ax : -ax, 0.0), q2 = pn + vec2(0.0, t ? -ay : ay);\n"
	"    if (!onl(q1, p0, p1) || !onl(q2, p0, p1)) return vec2(-1.0, 1.0);\n"
	"    return vec2(abs(2.0 * (pn.x - p0.x) + ax), abs(2.0 * (p1.x - p0.x + ax)));\n"
	"}\n"
	"void main() {\n"
	"    vec2 P = floor(gl_FragCoord.xy);\n"
	"    int ci = int(floor(v_ci.x + 0.5)) * 10;\n"
	"    float ln = floor(v_ci.y + 0.5);\n"
	"    vec4 c0 = u_cmd[ci], c1 = u_cmd[ci + 1], c2 = u_cmd[ci + 2], c3 = u_cmd[ci + 3];\n"
	"    vec4 c4 = u_cmd[ci + 4], c5 = u_cmd[ci + 5], c6 = u_cmd[ci + 6];\n"
	"    float pmod = c2.x, colr = c2.y, srca = c2.z, size = c2.w;\n"
	"    float kind = c3.x, flags = c3.z, mode = c3.w;\n"
	/* clips (Kronos clip(): user clip by CMDPMOD bits 9-10, system clip x2/y2), mesh ((x + y) even not drawn) */
	"    if (P.x > c5.x || P.y > c5.y) discard;\n"
	"    float uc = gx_bits(pmod, 9.0, 2.0);\n"
	"    bool inu = P.x >= c4.x && P.y >= c4.y && P.x <= c4.z && P.y <= c4.w;\n"
	"    if ((uc > 1.5 && uc < 2.5 && !inu) || (uc > 2.5 && inu)) discard;\n"
	"    if (gx_bit(pmod, 8.0) > 0.5 && mod(P.x + P.y, 2.0) < 0.5) discard;\n"
	/* coverage and the texture coordinate (ut, vt) as Kronos's dp / line index give them */
	"    vec2 A = c0.xy, B = c0.zw, C = c1.xy, D = c1.zw;\n"
	"    float tw = gx_bits(size, 8.0, 6.0) * 8.0, th = mod(size, 256.0);\n"
	"    float ut, vt, gdl, gdr, tx0 = 0.0, ty0 = 0.0;\n"	/* gdl / gdr: Gouraud fractions along A-D and B-C; tx0 / ty0: texel */
	"    if (kind > 1.5) {\n"
	"        vec2 f = online(P, A, B);\n"
	"        if (f.x < 0.0) discard;\n"
	"        ut = gx_div(f.x, f.y); vt = 0.5; gdl = 0.5; gdr = 0.5;\n"
	"    } else if (ln < -0.5) {\n"	/* axis-aligned rectangle: Kronos's lines are its rows; u = (k + 0.5) / (L + 1) */
	"        float nx = 2.0 * abs(P.x - A.x) + 1.0, dx = 2.0 * (abs(B.x - A.x) + 1.0);\n"
	"        float ny = 2.0 * abs(P.y - A.y) + 1.0, dy = 2.0 * (abs(D.y - A.y) + 1.0);\n"
	"        ut = gx_div(nx, dx); vt = gx_div(ny, dy);\n"
	"        tx0 = idiv(nx * tw, dx); ty0 = idiv(ny * th, dy);\n"
	"        gdl = vt; gdr = vt;\n"
	"    } else {\n"	/* one line of Kronos's drawQuad */
	"        vec2 L = floor(v_lr.xy + 0.5), R = floor(v_lr.zw + 0.5);\n"
	"        vec2 f = online(P, L, R);\n"
	"        if (f.x < 0.0 && gx_bit(flags, 3.0) > 0.5) f = online_aa(P, L, R);\n"
	"        if (f.x < 0.0) discard;\n"
	"        ut = gx_div(f.x, f.y); vt = gx_div(ln + 0.5, c6.x);\n"
	"        tx0 = idiv(f.x * tw, f.y); ty0 = idiv((2.0 * ln + 1.0) * th, 2.0 * c6.x);\n"
	"        float il = c6.z > c6.w ? ln : idiv(ln * c6.z, c6.w), ir = c6.z > c6.w ? idiv(ln * c6.w, c6.z) : ln;\n"
	"        gdl = gx_div(il + 0.5, c6.z); gdr = gx_div(ir + 0.5, c6.w);\n"
	"    }\n"
	/* the code (Kronos getColor) */
	"    float col;\n"
	"    if (kind > 0.5) col = colr;\n"
	"    else {\n"
	"        float tx = min(tx0, tw - 1.0), ty = min(ty0, th - 1.0);\n"
	"        if (gx_bit(c3.y, 0.0) > 0.5) tx = tw - 1.0 - tx;\n"
	"        if (gx_bit(c3.y, 1.0) > 0.5) ty = th - 1.0 - ty;\n"
	"        float pos = ty * tw + tx, cm = gx_bits(pmod, 3.0, 3.0);\n"
	"        bool spd = gx_bit(pmod, 6.0) > 0.5, endc = gx_bit(pmod, 7.0) < 0.5;\n"
	"        float base = mod(srca * 8.0, 524288.0), dot;\n"
	"        if (cm < 1.5) {\n"
	"            float b = ram_byte(srca * 8.0 + floor(pos * 0.5));\n"
	"            dot = mod(tx, 2.0) < 0.5 ? floor(b / 16.0) : mod(b, 16.0);\n"
	"            if (endc && dot == 15.0) discard;\n"
	"            if (dot == 0.0 && !spd) discard;\n"
	"            col = cm < 0.5 ? dot + floor(colr / 16.0) * 16.0 : ram_word(colr * 8.0 + dot * 2.0);\n"
	"        } else if (cm < 4.5) {\n"
	"            dot = ram_byte(base + pos);\n"
	"            if (endc && dot == 255.0) discard;\n"
	"            if (dot == 0.0 && !spd) discard;\n"
	"            float m = cm < 2.5 ? 64.0 : (cm < 3.5 ? 128.0 : 256.0);\n"
	"            col = mod(dot, m) + floor(colr / m) * m;\n"
	"        } else if (cm < 5.5) {\n"
	"            dot = ram_word(base + pos * 2.0);\n"
	"            if (endc && dot == 32767.0) discard;\n"
	"            if (dot < 32768.0 && !spd) discard;\n"
	"            col = dot;\n"
	"        } else col = 0.0;\n"
	"        if (endc && gx_bit(flags, 2.0) > 0.5) {\n"
	"            vec4 et = u_end[int(floor(ty * 0.25))];\n"
	"            float ei = mod(ty, 4.0);\n"
	"            if (tx > (ei < 0.5 ? et.x : (ei < 1.5 ? et.y : (ei < 2.5 ? et.z : et.w)))) discard;\n"
	"        }\n"
	"    }\n"
	"    if (gx_bit(flags, 0.0) > 0.5) col = mod(col, 256.0);\n"
	/* colour calculation on the code (Kronos getColoredPixel variants) */
	"    float old = 0.0;\n"
	"    if (gx_bit(flags, 1.0) > 0.5) {\n"
	"        vec4 d = texelFetch(u_dst, ivec2(P), 0);\n"
	"        old = gx_byte(d.b) * 256.0 + gx_byte(d.a);\n"
	"    }\n"
	"    if (mode > 7.5) col = old >= 32768.0 ? old : old + 32768.0;\n"
	"    else if (mode > 0.5) {\n"
	"        vec3 c = vec3(mod(col, 32.0), gx_bits(col, 5.0, 5.0), gx_bits(col, 10.0, 5.0));\n"
	"        float msb = floor(col / 32768.0);\n"
	"        if (mode > 3.5) {\n"
	"            vec4 g7 = u_cmd[ci + 7], g8 = u_cmd[ci + 8], g9 = u_cmd[ci + 9];\n"
	"            vec3 gl = mix(g7.xyz, g9.yzw, gdl);\n"
	"            vec3 gr = mix(vec3(g7.w, g8.xy), vec3(g8.zw, g9.x), gdr);\n"
	"            c = min(floor(clamp(c + mix(gl, gr, ut), 0.0, 31.0) + 0.0009765625), 31.0);\n"
	"        }\n"
	"        vec3 o = vec3(mod(old, 32.0), gx_bits(old, 5.0, 5.0), gx_bits(old, 10.0, 5.0));\n"
	"        bool om = old >= 32768.0;\n"
	"        if (mode < 1.5) { if (om) { c = floor(o * 0.5); msb = 1.0; } }\n"
	"        else if ((mode > 1.5 && mode < 2.5) || (mode > 5.5 && mode < 6.5)) c = floor(c * 0.5);\n"
	"        else if ((mode > 2.5 && mode < 3.5) || mode > 6.5) { if (om) c = floor((c + o) * 0.5); }\n"
	"        col = msb * 32768.0 + c.x + c.y * 32.0 + c.z * 1024.0;\n"
	"    }\n"
	"    o_color = vec4(0.0, 0.0, floor(col / 256.0), mod(col, 256.0)) / 255.0;\n"
	"}\n";

/* fill: u_val.y = 0: the rectangle with code u_val.x (erase); 1: one CPU-written row, u_row[i / 4][i % 4] = 65536 +
   code for a written pixel, 0 for one the CPU did not write */
static const char vs_fill[] =
	"layout(location = 0) in vec2 a_pos;\n" UB_FILL
	"void main() { gl_Position = gx_position(a_pos, u_size.xy); }\n";
static const char fs_fill[] =
	UB_FILL
	"layout(location = 0) out vec4 o_color;\n"
	"void main() {\n"
	"    float v = u_val.x;\n"
	"    if (u_val.y > 0.5) {\n"
	"        float x = floor(gl_FragCoord.x);\n"
	"        vec4 r = u_row[int(floor(x * 0.25))];\n"
	"        float i = mod(x, 4.0);\n"
	"        v = i < 0.5 ? r.x : (i < 1.5 ? r.y : (i < 2.5 ? r.z : r.w));\n"
	"        if (v < 65535.5) discard;\n"
	"        v -= 65536.0;\n"
	"    }\n"
	"    o_color = vec4(0.0, 0.0, floor(v / 256.0), mod(v, 256.0)) / 255.0;\n"
	"}\n";

int gxr_vdp1_init(void)
{
	static const char *const s_draw[] = { "u_ram", "u_dst", NULL };
	int i;
	p_draw = gx_prog_create("vdp1_draw", vs_draw, fs_draw, GX_VL_P2T2C4, s_draw);
	p_fill = gx_prog_create("vdp1_fill", vs_fill, fs_fill, GX_VL_P2, NULL);
	t_ram = gx_tex_create(1024, 128, GX_RGBA8, GX_TEX_TARGET);
	for (i = 0; i < 2; i++)
		t_fb[i] = gx_tex_create(FB_W, FB_H, GX_RGBA8, GX_TEX_TARGET);
	t_dst = gx_tex_create(FB_W, FB_H, GX_RGBA8, GX_TEX_TARGET);
	if (!p_draw || !p_fill || !t_ram || !t_fb[0] || !t_fb[1] || !t_dst)
		return 0;
	/* GL textures start undefined: every target starts as code 0 (transparent) */
	for (i = 0; i < 2; i++) {
		gx_set_target(t_fb[i]);
		gx_clear(0.0f, 0.0f, 0.0f, 0.0f);
	}
	gx_set_target(t_ram);
	gx_clear(0.0f, 0.0f, 0.0f, 0.0f);
	return 1;
}

gx_tex *gxr_vdp1_fb(unsigned frame)
{
	return t_fb[frame & 1];
}

/* ---- the batch ---- */
#define VF 8			/* floats per vertex: x, y, command slot, line index (-1 box), L.x, L.y, R.x, R.y */
#define VMAX (6 * 2048)		/* vertices per draw */
static float ub[UB_CMD + BATCH * CV * 4];
static float vtx[VMAX * VF];
static unsigned nb, nv;
static int batch_frame, batch_dst;
static float cur_c[CV][4];	/* the command being added (re-entered when its lines overflow a draw) */
static float cur_ci;

void gxr_vdp1_flush(void)
{
	float *v;
	if (!nb)
		return;
	gx_set_target(t_fb[batch_frame]);
	gx_blend(GX_BLEND_NONE);
	gx_use(p_draw);
	gx_bind_tex(0, t_ram);
	gx_bind_tex(1, batch_dst ? t_dst : t_ram);
	ub[0] = (float)FB_W;
	ub[1] = (float)FB_H;
	ub[2] = ub[3] = 0.0f;
	gx_uniforms(ub, (UB_CMD + nb * CV * 4) * sizeof(float));
	if (nv) {
		v = (float *)gx_vtx_alloc(nv * VF * sizeof(float));
		memcpy(v, vtx, nv * VF * sizeof(float));
		gx_draw_triangles(v, nv);
		gxr_vdp1_stats.draws++;
	}
	nb = nv = 0;
	batch_dst = 0;
}

/* a command's slot in the batch; the box x0..x1, y0..y1 is what a destination read copies */
static void cmd_begin(const float c[CV][4], int x0, int y0, int x1, int y1, int frame, int need_dst, const float *endtab)
{
	if (nb && (frame != batch_frame || nb >= BATCH || need_dst || endtab))
		gxr_vdp1_flush();
	if (need_dst) {
		gx_copy_rect(t_dst, x0, y0, t_fb[frame], x0, y0, x1 - x0 + 1, y1 - y0 + 1);
		gxr_vdp1_stats.copies++;
	}
	if (endtab) {
		memcpy(ub + UB_END, endtab, 256 * sizeof(float));
		gxr_vdp1_stats.endtabs++;
	}
	memcpy(cur_c, c, sizeof(cur_c));
	memcpy(ub + UB_CMD + nb * CV * 4, c, CV * 4 * sizeof(float));
	cur_ci = (float)nb;
	nb++;
	batch_frame = frame;
	batch_dst = need_dst;
}

static void cmd_end(int alone)
{
	if (alone)
		gxr_vdp1_flush();
}

/* room for n more vertices of the current command: a full draw is issued and the command re-entered as slot 0 (the
   end table stays in the uniform data, a destination copy stays valid: it holds the frame before the command) */
static void vtx_room(unsigned n)
{
	int dst = batch_dst;
	if (nv + n <= VMAX)
		return;
	gxr_vdp1_flush();
	memcpy(ub + UB_CMD, cur_c, CV * 4 * sizeof(float));
	cur_ci = 0.0f;
	nb = 1;
	batch_dst = dst;
}

static void put_tri2(const float xy[4][2], float line, const float lr[4])
{
	static const int order[6] = { 0, 1, 2, 0, 2, 3 };
	float *q;
	int i;
	vtx_room(6);
	q = vtx + nv * VF;
	for (i = 0; i < 6; i++, q += VF) {
		q[0] = xy[order[i]][0];
		q[1] = xy[order[i]][1];
		q[2] = cur_ci;
		q[3] = line;
		q[4] = lr[0];
		q[5] = lr[1];
		q[6] = lr[2];
		q[7] = lr[3];
	}
	nv += 6;
}

/* the whole box x0..x1, y0..y1 (rectangles, line commands) */
static void put_box(int x0, int y0, int x1, int y1)
{
	const float xy[4][2] = { { (float)x0, (float)y0 }, { (float)x1 + 1.0f, (float)y0 },
				 { (float)x1 + 1.0f, (float)y1 + 1.0f }, { (float)x0, (float)y1 + 1.0f } };
	const float z[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	put_tri2(xy, -1.0f, z);
}

/* one drawQuad line L-R: a band 2 pixels each side of the ideal line along its major axis (Kronos's isOnLine and
   onChangeAliased dots lie within 1.5 of it), the line's bounding box along the major axis */
static void put_line(int idx, int lx, int ly, int rx, int ry)
{
	const float lr[4] = { (float)lx, (float)ly, (float)rx, (float)ry };
	float xy[4][2];
	int dx = rx - lx, dy = ry - ly;
	if ((dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy)) {
		float s = dx ? (float)dy / (float)dx : 0.0f;
		float xa = (float)(lx < rx ? lx : rx), xb = (float)(lx < rx ? rx : lx) + 1.0f;
		float ya = (float)ly + 0.5f + (xa - (float)lx - 0.5f) * s, yb = (float)ly + 0.5f + (xb - (float)lx - 0.5f) * s;
		xy[0][0] = xa; xy[0][1] = ya - 2.0f;
		xy[1][0] = xb; xy[1][1] = yb - 2.0f;
		xy[2][0] = xb; xy[2][1] = yb + 2.0f;
		xy[3][0] = xa; xy[3][1] = ya + 2.0f;
	} else {
		float s = (float)dx / (float)dy;
		float ya = (float)(ly < ry ? ly : ry), yb = (float)(ly < ry ? ry : ly) + 1.0f;
		float xa = (float)lx + 0.5f + (ya - (float)ly - 0.5f) * s, xb = (float)lx + 0.5f + (yb - (float)ly - 0.5f) * s;
		xy[0][0] = xa - 2.0f; xy[0][1] = ya;
		xy[1][0] = xa + 2.0f; xy[1][1] = ya;
		xy[2][0] = xb + 2.0f; xy[2][1] = yb;
		xy[3][0] = xb - 2.0f; xy[3][1] = yb;
	}
	put_tri2((const float(*)[2])xy, (float)idx, lr);
	gxr_vdp1_stats.lines++;
}

/* one entry (a sprite / polygon box, or one line segment) covering pixels x0..x1, y0..y1 */
static void add_entry(const float c[CV][4], int x0, int y0, int x1, int y1, int frame, int need_dst, const float *endtab)
{
	cmd_begin(c, x0, y0, x1, y1, frame, need_dst, endtab);
	put_box(x0, y0, x1, y1);
	cmd_end(need_dst || endtab);
}

/* ---- end codes (Kronos getEndIndex: a texture row ends at its third end code) ---- */
#define ECACHE 512
struct ecache {
	uint32_t srca, size, cm, stamp, valid, any;
	float tab[256];
};
static struct ecache ecache[ECACHE];

static unsigned dot_at(uint32_t base, uint32_t srca, int cm, unsigned tw, unsigned x, unsigned y)
{
	unsigned pos = y * tw + x, b;
	switch (cm) {
	case 0:
	case 1:
		b = ram[(srca * 8 + pos / 2) & 0x7FFFF];
		return (x & 1) ? (b & 0xF) : (b >> 4);
	case 5:
		return ((unsigned)ram[(base + pos * 2) & 0x7FFFF] << 8) | ram[(base + pos * 2 + 1) & 0x7FFFF];
	default:
		return ram[(base + pos) & 0x7FFFF];
	}
}

/* NULL when no row of the texture ends early (the shader's end-code check of each dot is enough) */
static const float *end_table(uint32_t srca, uint32_t size, int cm)
{
	unsigned tw = ((size >> 8) & 0x3F) * 8, th = size & 0xFF, x, y, n, p, p0, p1;
	uint32_t base = (srca * 8) & 0x7FFFF, bytes, h;
	unsigned endc = cm < 2 ? 0xF : (cm == 5 ? 0x7FFF : 0xFF);
	struct ecache *e;
	if (!tw || !th || cm > 5)
		return NULL;
	bytes = cm < 2 ? tw * th / 2 : (cm == 5 ? tw * th * 2 : tw * th);
	h = (srca * 2654435761u) ^ (size * 40503u) ^ (unsigned)cm;
	e = &ecache[(h >> 7) % ECACHE];
	p0 = base >> 12;
	p1 = (base + (bytes ? bytes - 1 : 0)) >> 12;
	if (e->valid && e->srca == srca && e->size == size && e->cm == (uint32_t)cm) {
		int fresh = 1;
		for (p = p0; p <= p1; p++)
			if (page_gen[p & 127] > e->stamp)
				fresh = 0;
		if (fresh)
			return e->any ? e->tab : NULL;
	}
	e->valid = 1;
	e->srca = srca;
	e->size = size;
	e->cm = (uint32_t)cm;
	e->stamp = gen_now;
	e->any = 0;
	for (y = 0; y < 256; y++) {
		e->tab[y] = 1024.0f;
		if (y >= th)
			continue;
		for (x = 0, n = 0; x < tw; x++)
			if (dot_at(base, srca, cm, tw, x, y) == endc && ++n > 2) {
				e->tab[y] = (float)x;
				e->any = 1;
				break;
			}
	}
	return e->any ? e->tab : NULL;
}

/* the GPU copy of VDP1 RAM read back against the shadow (shot frames): differing pages, the first one */
unsigned gxr_vdp1_check_ram(int *first, char *detail, unsigned dsize)
{
	static uint8_t buf[0x80000];
	unsigned p, bad = 0, i, nb;
	*first = -1;
	detail[0] = 0;
	gxr_vdp1_flush();
	if (!t_ram || !gx_readback(t_ram, buf, 1024 * 4))
		return 9999;
	for (p = 0; p < 128; p++)
		if (memcmp(buf + p * 4096, ram + p * 4096, 4096)) {
			if (*first < 0) {
				const uint8_t *g = buf + p * 4096, *s = ram + p * 4096;
				*first = (int)p;
				for (i = 0, nb = 0; i < 4096; i++)
					nb += g[i] != s[i];
				for (i = 0; i < 4096 && g[i] == s[i]; i++)
					;
				i &= ~3u;
				snprintf(detail, dsize, "bytes=%u at=%u gpu=%02x%02x%02x%02x ram=%02x%02x%02x%02x gen=%u/%u", nb, i,
					 g[i], g[i + 1], g[i + 2], g[i + 3], s[i], s[i + 1], s[i + 2], s[i + 3],
					 (unsigned)page_gen[p], (unsigned)gen_now);
			}
			bad++;
		}
	return bad;
}

/* ---- events ---- */
void gxr_vdp1_pages(const uint32_t *p)
{
	uint32_t n = *p++, i;
	uint64_t t0 = vrec_ticks();
	for (i = 0; i < n; i++, p += 1 + 1024)
		if (p[0] < 128) {
			memcpy(ram + p[0] * 4096, p + 1, 4096);
			page_gen[p[0]] = ++gen_now;
			if (gxr_gpu_up) {
				gxr_vdp1_flush();	/* the batched commands read the RAM as it was */
				gxr_upload_row(t_ram, p[0], (const uint8_t *)(p + 1));
			}
		}
	gxr_vdp1_stats.ticks += vrec_ticks() - t0;
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

static void set_common(float c[CV][4], const vdp1cmd_struct *k, const struct vrec_vdp1_regs *r, float kind, int flags,
		       int mode)
{
	int i;
	memset(c, 0, CV * 4 * sizeof(float));
	c[2][0] = (float)k->CMDPMOD;
	c[2][1] = (float)k->CMDCOLR;
	c[2][2] = (float)k->CMDSRCA;
	c[2][3] = (float)k->CMDSIZE;
	c[3][0] = kind;
	c[3][1] = (float)(k->flip & 3);
	c[3][2] = (float)flags;
	c[3][3] = (float)mode;
	c[4][0] = (float)r->userclip_x1;
	c[4][1] = (float)r->userclip_y1;
	c[4][2] = (float)r->userclip_x2;
	c[4][3] = (float)r->userclip_y2;
	c[5][0] = (float)r->sysclip_x2;
	c[5][1] = (float)r->sysclip_y2;
	for (i = 0; i < 12; i++)
		c[7 + i / 4][i % 4] = roundf((k->G[i] + 0.5f) * 31.0f) - 15.5f;	/* 31 G exactly (k - 15.5) */
}

/* the box a command covers, clipped to [0, system clip]; 0 when Kronos does not draw it */
static int box(int minx, int miny, int maxx, int maxy, const vdp1cmd_struct *k, const struct vrec_vdp1_regs *r,
	       int *x0, int *y0, int *x1, int *y1)
{
	int sx = r->sysclip_x2, sy = r->sysclip_y2;
	*x0 = imax(imin(minx, sx), 0);
	*y0 = imax(imin(miny, sy), 0);
	*x1 = imax(imin(maxx, sx), 0);
	*y1 = imax(imin(maxy, sy), 0);
	/* Kronos drawPolygonLine: a top-left corner on the system clip's edge draws nothing */
	if (*x0 == sx || *y0 == sy)
		return 0;
	if (((k->CMDPMOD >> 9) & 3) == 2) {	/* drawing inside the user clip only */
		*x0 = imax(*x0, r->userclip_x1);
		*y0 = imax(*y0, r->userclip_y1);
		*x1 = imin(*x1, r->userclip_x2);
		*y1 = imin(*y1, r->userclip_y2);
	}
	*x1 = imin(*x1, FB_W - 1);
	*y1 = imin(*y1, FB_H - 1);
	return *x1 >= *x0 && *y1 >= *y0;
}

static void line_entry(float c[CV][4], int ax, int ay, int bx, int by, const vdp1cmd_struct *k,
		       const struct vrec_vdp1_regs *r, int frame, int need_dst)
{
	int x0, y0, x1, y1;
	/* Kronos drawLine -> drawPolygonLine(A, B): Bound = min of the two clamped end points */
	if (!box(imin(ax, bx), imin(ay, by), imax(ax, bx), imax(ay, by), k, r, &x0, &y0, &x1, &y1)) {
		gxr_vdp1_stats.skipped++;
		return;
	}
	c[0][0] = (float)ax;
	c[0][1] = (float)ay;
	c[0][2] = (float)bx;
	c[0][3] = (float)by;
	add_entry((const float(*)[4])c, x0, y0, x1, y1, frame, need_dst, NULL);
}

static int iabs(int a) { return a < 0 ? -a : a; }

/* ---- Kronos drawQuad (vdp1_compute.c): lines between the Bresenham points of A-D and B-C ---- */
#define BMAX 16384
struct ipt { int x, y; };
static struct ipt bl_pts[BMAX], br_pts[BMAX];

/* computeBresenhamLinePoints; 0 when the edge is longer than BMAX points */
static int bres(int x1, int y1, int x2, int y2, struct ipt *d)
{
	int dx = iabs(x2 - x1), sx = x1 < x2 ? 1 : -1, dy = -iabs(y2 - y1), sy = y1 < y2 ? 1 : -1;
	int err = dx + dy, e2, i = 0;
	if (imax(dx, -dy) + 1 > BMAX)
		return 0;
	for (;;) {
		d[i].x = x1;
		d[i].y = y1;
		i++;
		if (x1 == x2 && y1 == y2)
			break;
		e2 = 2 * err;
		if (e2 >= dy) {
			err += dy;
			x1 += sx;
		}
		if (e2 <= dx) {
			err += dx;
			y1 += sy;
		}
	}
	return i;
}

static void quad_lines(float c[CV][4], const vdp1cmd_struct *k, const struct vrec_vdp1_regs *r, int x0, int y0, int x1,
		       int y1, int frame, int need_dst, const float *et)
{
	int li = bres(k->CMDXA, k->CMDYA, k->CMDXD, k->CMDYD, bl_pts);
	int ri = bres(k->CMDXB, k->CMDYB, k->CMDXC, k->CMDYC, br_pts);
	int n, i, a = 0, idl = 0, idr = 0, cx = r->sysclip_x2 + 1, cy = r->sysclip_y2 + 1;
	if (!li || !ri) {
		gxr_vdp1_stats.skipped++;
		return;
	}
	n = imax(li, ri);
	c[6][0] = (float)n;
	c[6][1] = 0.0f;
	c[6][2] = (float)li;
	c[6][3] = (float)ri;
	cmd_begin((const float(*)[4])c, x0, y0, x1, y1, frame, need_dst, et);
	for (i = 0; i < n; i++) {
		const struct ipt *L, *R;
		int keep;
		if (li > ri) {
			a += ri;
			idl = i;
		} else {
			a += li;
			idr = i;
		}
		L = &bl_pts[idl];
		R = &br_pts[idr];
		/* Kronos's visibility test of a line (the two branches differ) */
		if (li > ri)
			keep = (L->y < cy || L->x < cx || R->y < cy || R->x < cx) && (L->y >= 0 || L->x >= 0 || R->y >= 0 || R->x >= 0);
		else
			keep = (L->y < cy || R->y < cy) && (L->x < cx || R->x < cx) && (L->x >= 0 || R->x >= 0) &&
			       (L->y >= 0 || R->y >= 0);
		/* and ours: a line wholly outside the command's drawn box has no dot to draw */
		if (keep && imax(L->x, R->x) >= x0 && imin(L->x, R->x) <= x1 && imax(L->y, R->y) >= y0 &&
		    imin(L->y, R->y) <= y1)
			put_line(i, L->x, L->y, R->x, R->y);
		if (li > ri) {
			if (a >= li) {
				a -= li;
				idr++;
			}
		} else if (a >= ri) {
			a -= ri;
			idl++;
		}
	}
	cmd_end(need_dst || et);
}

void gxr_vdp1_cmd(int kind, const void *ev, uint32_t size)
{
	const struct vrec_vdp1_cmd_ev *e = (const struct vrec_vdp1_cmd_ev *)ev;
	const vdp1cmd_struct *k;
	const struct vrec_vdp1_regs *r;
	float c[CV][4];
	int frame, is8, mode, need_dst, flags, cc;
	uint32_t pmod;
	uint64_t t0;
	if (!gxr_gpu_up || size < sizeof(*e))
		return;
	t0 = vrec_ticks();
	k = &e->cmd;
	r = &e->regs;
	frame = (int)(e->drawframe & 1);
	pmod = k->CMDPMOD;
	is8 = (int)(gxr_vdp1_tvmr & 1);
	cc = (int)(pmod & 7);
	gxr_vdp1_stats.cmds++;
	/* Kronos getProgramLine: MSB on first; colour calculation only on a 16-bit framebuffer; mode 5 draws nothing */
	if (pmod & 0x8000)
		mode = 8;
	else if (is8)
		mode = 0;
	else if (cc == 5) {
		gxr_vdp1_stats.skipped++;
		goto out;
	} else
		mode = cc;
	need_dst = mode == 8 || mode == 1 || mode == 3 || mode == 7;
	flags = (is8 ? 1 : 0) | (need_dst ? 2 : 0);
	if (kind == VREC_K_LINE || kind == VREC_K_POLYLINE) {
		set_common(c, k, r, 2.0f, flags, mode);
		line_entry(c, k->CMDXA, k->CMDYA, k->CMDXB, k->CMDYB, k, r, frame, need_dst);
		if (kind == VREC_K_POLYLINE) {
			line_entry(c, k->CMDXB, k->CMDYB, k->CMDXC, k->CMDYC, k, r, frame, need_dst);
			line_entry(c, k->CMDXC, k->CMDYC, k->CMDXD, k->CMDYD, k, r, frame, need_dst);
			line_entry(c, k->CMDXD, k->CMDYD, k->CMDXA, k->CMDYA, k, r, frame, need_dst);
		}
	} else if (kind <= VREC_K_POLYGON) {
		int x0, y0, x1, y1, textured = kind != VREC_K_POLYGON;
		const float *et = NULL;
		int minx = imin(imin(k->CMDXA, k->CMDXB), imin(k->CMDXC, k->CMDXD));
		int miny = imin(imin(k->CMDYA, k->CMDYB), imin(k->CMDYC, k->CMDYD));
		int maxx = imax(imax(k->CMDXA, k->CMDXB), imax(k->CMDXC, k->CMDXD));
		int maxy = imax(imax(k->CMDYA, k->CMDYB), imax(k->CMDYC, k->CMDYD));
		/* a textured command without a texture (w or h 0): vdp1.c still calls the renderer; nothing to sample */
		if ((textured && (!((k->CMDSIZE >> 8) & 0x3F) || !(k->CMDSIZE & 0xFF))) ||
		    !box(minx, miny, maxx, maxy, k, r, &x0, &y0, &x1, &y1)) {
			gxr_vdp1_stats.skipped++;
			goto out;
		}
		if (textured && !(pmod & 0x80)) {
			et = end_table(k->CMDSRCA, k->CMDSIZE, (int)((pmod >> 3) & 7));
			if (et)
				flags |= 4;
		}
		set_common(c, k, r, textured ? 0.0f : 1.0f, flags, mode);
		c[0][0] = (float)k->CMDXA;
		c[0][1] = (float)k->CMDYA;
		c[0][2] = (float)k->CMDXB;
		c[0][3] = (float)k->CMDYB;
		c[1][0] = (float)k->CMDXC;
		c[1][1] = (float)k->CMDYC;
		c[1][2] = (float)k->CMDXD;
		c[1][3] = (float)k->CMDYD;
		if (k->CMDYA == k->CMDYB && k->CMDYD == k->CMDYC && k->CMDXA == k->CMDXD && k->CMDXB == k->CMDXC) {
			c[6][1] = 1.0f;
			add_entry((const float(*)[4])c, x0, y0, x1, y1, frame, need_dst, et);
		} else {
			/* Kronos's antialiased line test: uniform `antialiased` = DISTORTED or POLYGON */
			if (kind == VREC_K_DISTORTED || kind == VREC_K_POLYGON)
				c[3][2] = (float)(flags | 8);
			quad_lines(c, k, r, x0, y0, x1, y1, frame, need_dst, et);
		}
	}
out:
	gxr_vdp1_stats.ticks += vrec_ticks() - t0;
}

static void fill_quad(int x0, int y0, int x1, int y1)
{
	float *v = (float *)gx_vtx_alloc(6 * 2 * sizeof(float));
	v[0] = (float)x0; v[1] = (float)y0; v[2] = (float)x1; v[3] = (float)y0; v[4] = (float)x1; v[5] = (float)y1;
	v[6] = (float)x0; v[7] = (float)y0; v[8] = (float)x1; v[9] = (float)y1; v[10] = (float)x0; v[11] = (float)y1;
	gx_draw_triangles(v, 6);
}

static float fub[8 + 512];

/* erase (Kronos VIDCSEraseWriteVdp1 / vdp1_clear): EWDR over the EWLR/EWRR rectangle, both ends included */
void gxr_vdp1_erase(const struct vrec_vdp1_erase *e)
{
	int shift = (e->tvmr & 1) ? 4 : 3, x1, y1, x2, y2;
	if (!gxr_gpu_up)
		return;
	x1 = (int)((e->ewlr >> 9) & 0x3F) << shift;
	y1 = (int)(e->ewlr & 0x1FF);
	x2 = ((int)((e->ewrr >> 9) & 0x7F) << shift) - 1;
	y2 = (int)(e->ewrr & 0x1FF);
	if (x2 == -1 || y2 == 0 || x1 >= x2 || y1 > y2)
		return;
	x2 = imin(x2, FB_W - 1);
	y2 = imin(y2, FB_H - 1);
	gxr_vdp1_flush();
	gx_set_target(t_fb[e->frame & 1]);
	gx_blend(GX_BLEND_NONE);
	gx_use(p_fill);
	memset(fub, 0, 8 * sizeof(float));
	fub[0] = (float)FB_W;
	fub[1] = (float)FB_H;
	fub[4] = (float)(e->ewdr & 0xFFFF);
	gx_uniforms(fub, 8 * sizeof(float) + 128 * 16);
	fill_quad(x1, y1, x2 + 1, y2 + 1);
}

/* rows the CPU wrote into a framebuffer (vid_gx2.c record_fb_rows): its written pixels over the drawing */
void gxr_vdp1_fb_cpu(const uint32_t *p)
{
	uint32_t frame = p[0] & 1, n = p[1], i, x;
	if (!gxr_gpu_up)
		return;
	gxr_vdp1_flush();
	p += 2;
	for (i = 0; i < n; i++, p += 1 + 512) {
		uint32_t row = p[0];
		if (row >= 256)
			continue;
		gx_set_target(t_fb[frame]);
		gx_blend(GX_BLEND_NONE);
		gx_use(p_fill);
		fub[0] = (float)FB_W;
		fub[1] = (float)FB_H;
		fub[2] = fub[3] = 0.0f;
		fub[4] = 0.0f;
		fub[5] = 1.0f;
		fub[6] = fub[7] = 0.0f;
		for (x = 0; x < 512; x++)
			fub[8 + x] = (p[1 + x] & 0xFF000000u) ? 65536.0f + (float)(p[1 + x] & 0xFFFF) : 0.0f;
		gx_uniforms(fub, sizeof(fub));
		fill_quad(0, (int)row, 512, (int)row + 1);
	}
}
