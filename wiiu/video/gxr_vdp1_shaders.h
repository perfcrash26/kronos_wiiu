/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_vdp1_shaders.h: the GLSL sources of the VDP1 passes (command draw, fill), for gxr_shaders.c only (the program
 * table: offline .gsh on the Wii U, the same text on the x86 GL twin). */
#ifndef GXR_VDP1_SHADERS_H
#define GXR_VDP1_SHADERS_H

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

#endif
