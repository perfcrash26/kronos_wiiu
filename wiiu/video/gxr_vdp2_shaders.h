/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_vdp2_shaders.h: the GLSL sources of the VDP2 passes (upload, NBG / RBG layers, compose), for gxr_vdp2.c only:
 * it includes this once and builds the programs in gxr_vdp2_init. Compiled on the console by CafeGLSL, on x86 by
 * Mesa (the GL mirror). */
#ifndef GXR_VDP2_SHADERS_H
#define GXR_VDP2_SHADERS_H

/* every program: a quad in pixels; the vertex shader declares the same uniform block as the fragment shader (GL links
   blocks of one name across stages only when they match) */
#define VS_QUAD(UB) \
	"layout(location = 0) in vec2 a_pos;\n" UB \
	"void main() { gl_Position = gx_position(a_pos, u_size.xy); }\n"
#define UB_UPLOAD "layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_data[512]; };\n"
#define UB_NBG "layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_p[12]; vec4 u_lines[512]; };\n"
#define UB_COMPOSE "layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_lay[4]; vec4 u_win;\n" \
	"                                              vec4 u_misc; vec4 u_misc2; vec4 u_spr[6]; vec4 u_rbg;\n" \
	"                                              vec4 u_cand[18]; };\n"
static const char vs_upload[] = VS_QUAD(UB_UPLOAD);
static const char vs_nbg[] = VS_QUAD(UB_NBG);
static const char vs_compose[] = VS_QUAD(UB_COMPOSE);
/* compose atlas fill (back screen, line colour screen, zero regions): u_size = (target w, h, rep, 0), u_f = (first row of
   the region, line-table row, slot) */
#define UB_CFILL "layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_f; };\n"
static const char vs_cfill[] = VS_QUAD(UB_CFILL);
static const char fs_cfill[] =
	UB_CFILL
	"layout(binding = 0) uniform sampler2D u_ctab;\n"
	"layout(location = 0) out vec4 o_color;\n"
	"void main() {\n"
	"    ivec2 ip = ivec2(floor(gl_FragCoord.xy));\n"
	"    float line = floor((float(ip.y) - u_f.x) / u_size.z);\n"
	"    o_color = texelFetch(u_ctab, ivec2(int(line) * 4 + int(u_f.z), int(u_f.y)), 0);\n"
	"}\n";

/* upload: u_data[i] = 16-bit halves 4i..4i+3 of the row (bytes 8i..8i+7); texel x = halves 2x, 2x+1 */
static const char fs_upload[] =
	UB_UPLOAD
	"layout(location = 0) out vec4 o_color;\n"
	"void main() {\n"
	"    float x = floor(gl_FragCoord.x);\n"
	"    float i = floor(x * 0.5);\n"
	"    vec4 d = u_data[int(i)];\n"
	"    vec2 h = (x - i * 2.0) < 0.5 ? d.xy : d.zw;\n"
	"    vec2 hi = floor(h / 256.0);\n"
	"    vec2 lo = h - hi * 256.0;\n"
	"    o_color = vec4(hi.x, lo.x, hi.y, lo.y) / 255.0;\n"
	"}\n";

/* bytes of VDP2 RAM and colour RAM (exact integers in floats) */
#define FS_VDP2_READ \
	"layout(binding = 0) uniform sampler2D u_vram;\n" \
	"layout(binding = 1) uniform sampler2D u_cram;\n" \
	"float pick(vec4 v, float c) { return c < 0.5 ? v.r : (c < 1.5 ? v.g : (c < 2.5 ? v.b : v.a)); }\n" \
	"vec4 vram_texel(float a) {\n" \
	"    float t = floor(mod(a, 524288.0) * 0.25);\n" \
	"    return texelFetch(u_vram, ivec2(int(mod(t, 1024.0)), int(floor(t / 1024.0))), 0);\n" \
	"}\n" \
	"float vram_byte(float a) {\n" \
	"    a = mod(a, 524288.0);\n" \
	"    return gx_byte(pick(vram_texel(a), mod(a, 4.0)));\n" \
	"}\n" \
	/* 16-bit word at an even address: one texel */ \
	"float vram_word(float a) {\n" \
	"    vec4 v = vram_texel(a);\n" \
	"    vec2 hl = mod(a, 4.0) < 1.0 ? v.rg : v.ba;\n" \
	"    return gx_byte(hl.x) * 256.0 + gx_byte(hl.y);\n" \
	"}\n" \
	/* colour RAM entry -> rgb 0-255 and the entry's MSB; mode 0/1 RGB555 (2048 x 16 bit), mode 2 RGB888 (1024 x 32) */ \
	"vec4 cram_color(float idx, float row, float mode) {\n" \
	"    if (mode < 1.5) {\n" \
	"        idx = mod(idx, 2048.0);\n" \
	"        float t = floor(idx * 0.5);\n" \
	"        vec4 v = texelFetch(u_cram, ivec2(int(t), int(row)), 0);\n" \
	"        vec2 hl = (idx - t * 2.0) < 0.5 ? v.rg : v.ba;\n" \
	"        float w = gx_byte(hl.x) * 256.0 + gx_byte(hl.y);\n" \
	"        return vec4(gx_bits(w, 0.0, 5.0) * 8.0, gx_bits(w, 5.0, 5.0) * 8.0, gx_bits(w, 10.0, 5.0) * 8.0,\n" \
	"                    gx_bit(w, 15.0));\n" \
	"    }\n" \
	"    idx = mod(idx, 1024.0);\n" \
	"    vec4 v = texelFetch(u_cram, ivec2(int(idx), int(row)), 0);\n" \
	"    float b0 = gx_byte(v.r);\n" \
	"    return vec4(gx_byte(v.a), gx_byte(v.b), gx_byte(v.g), floor(b0 / 128.0));\n" \
	"}\n"

/* NBG layer pass. Header (u_p):
 *  0 (bitmap, colour number, transparency on, colour-RAM mode)     1 (pattern-name words, pattern px 8|16, PNC supplement, aux)
 *  2 (planes w, planes h, colour-RAM offset, char number modulus)   3 plane base addresses of map planes A-D (bytes)
 *  4 (special priority mode, special CC mode, special code, bitmap special-priority bit)
 *  5 (bitmap w, bitmap h, bitmap address, bitmap palette base)      6 (char banks, pattern-name banks, VRSIZE, 8-dot delay)
 *  7 (bitmap special-CC bit, live colour-RAM row, model path, window culling)
 *  8 (vertical cell scroll on, table address, step, column width)  9 (mosaic w, mosaic h, VCS column bias, 0)
 * 10 (W0 on, W0 outside, W1 on, W1 outside)                         11 (window AND, lines in the window table, 0, 0)
 * Lines: u_lines[2l] = (x start in 1/256, y, colour-RAM row, shown + 2 * priority),
 *        u_lines[2l+1] = (x step in 1/256, W0 start + 2048 * end, W1 packed, Kronos linear bitmap start or -1).
 * Model paths (Kronos-GL's drawing routine): 0 cell tiles (Vdp2DrawMapTest), 1 cell per line (Vdp2DrawMapPerLine),
 * 2 bitmap tiles, 3 bitmap line scroll (Vdp2DrawBitmapLineScroll), 4 bitmap coordinate increment; real pictures: 0/2. */
static const char fs_nbg[] =
	UB_NBG
	"layout(location = 0) out vec4 o_color;\n"
	FS_VDP2_READ
	"float isprio(float code, float d) { return gx_bit(code, floor(mod(d, 16.0) * 0.5)); }\n"
	/* Kronos Vdp2CheckWindow: 1 = the point may be shown (area 1: inside the window, 0: outside) */
	"float winchk(float x, float y, float area, float which) {\n"
	"    if (y < 0.0 || y >= u_p[11].y) return 0.0;\n"
	"    vec4 w = u_lines[int(y) * 2 + 1];\n"
	"    float pk = which < 0.5 ? w.y : w.z;\n"
	"    float e = floor(pk / 2048.0), s = pk - e * 2048.0;\n"
	"    if (area > 0.5) { if (pk == 0.0) return 0.0; return (x >= s && x <= e) ? 1.0 : 0.0; }\n"
	"    if (pk == 0.0) return 1.0;\n"
	"    return (x < s || x > e) ? 1.0 : 0.0;\n"
	"}\n"
	/* Kronos Vdp2CheckWindowRange: a tile is drawn when one of its corners may be shown */
	"float tile_drawn(float x, float y, float w, float h) {\n"
	"    vec4 W = u_p[10];\n"
	"    float r = 0.0;\n"
	"    if (W.x > 0.5) r = max(max(winchk(x, y, W.y, 0.0), winchk(x + w, y, W.y, 0.0)),\n"
	"                           max(winchk(x + w, y + h, W.y, 0.0), winchk(x, y + h, W.y, 0.0)));\n"
	"    if (W.z > 0.5) r = max(r, max(max(winchk(x, y, W.w, 1.0), winchk(x + w, y, W.w, 1.0)),\n"
	"                                  max(winchk(x + w, y + h, W.w, 1.0), winchk(x, y + h, W.w, 1.0))));\n"
	"    return r;\n"
	"}\n"
	"void main() {\n"
	"    vec2 p = floor(gl_FragCoord.xy);\n"
	"    float model = u_size.w;\n"
	"    float line = floor(p.y / u_size.z);\n"
	"    float px = p.x;\n"
	"    if (u_p[9].x > 1.5) px = floor(gx_div(px + 0.5, u_p[9].x)) * u_p[9].x;\n"
	"    if (u_p[9].y > 1.5) line = floor(gx_div(line + 0.5, u_p[9].y)) * u_p[9].y;\n"
	"    int li = int(line) * 2;\n"
	"    vec4 L0 = u_lines[li], L1 = u_lines[li + 1];\n"
	"    o_color = vec4(0.0);\n"
	"    if (mod(L0.w, 2.0) < 0.5) return;\n"
	"    float prio = floor(L0.w * 0.5);\n"
	"    float cn = u_p[0].y, crow = L0.z, cmode = u_p[0].w;\n"
	"    float base, n, palbase, sfunc, scf;\n"
	"    if (u_p[0].x > 0.5) {\n"
	"        float w = u_p[5].x, h = u_p[5].y;\n"
	"        if (L1.w >= 0.0) n = L1.w + px;\n"	/* Kronos: one line read on from its start, no wrap */
	"        else {\n"
	"            float vx = mod(floor((L0.x + px * L1.x) / 256.0), w);\n"
	"            n = mod(L0.y, h) * w + vx;\n"
	"        }\n"
	"        base = u_p[5].z; palbase = u_p[5].w; sfunc = u_p[4].w; scf = u_p[7].x;\n"
	"        if (model < 0.5 && u_p[4].x > 0.5 && u_p[4].x < 1.5) prio = floor(prio * 0.5) * 2.0 + sfunc;\n"
	"    } else {\n"
	"        float pw = u_p[1].y;\n"
	"        float xs = px - 8.0 * u_p[6].w;\n"
	"        float sx0 = floor(L0.x / 256.0);\n"
	"        if (u_p[6].w > 0.5 && floor((xs + mod(sx0, pw)) / pw) < 0.0) return;\n"	/* Kronos skips that tile */
	"        float X = floor((L0.x + xs * L1.x) / 256.0);\n"
	"        float Y = L0.y;\n"
	"        if (u_p[8].x > 0.5) {\n"
	"            float cw = u_p[8].w;\n"
	"            float col = floor(gx_div(xs + mod(sx0, cw), cw)) + u_p[9].z;\n"
	"            Y += vram_word(u_p[8].y + col * u_p[8].z);\n"
	"        }\n"
	"        if (u_p[11].z > 0.5 && u_p[11].z < 1.5) { o_color = vec4(mod(X, 256.0), floor(mod(X, 65536.0) / 256.0), mod(Y, 256.0), floor(mod(Y, 65536.0) / 256.0)) / 255.0; return; }\n"
	"        if (u_p[7].w > 0.5 && tile_drawn(px - mod(X, pw), line - mod(Y, pw), pw, pw) < 0.5) return;\n"
	/* the map: 2 x 2 planes of planew x planeh pages of 512 x 512 dots */
	"        float pwd = 512.0 * u_p[2].x, phd = 512.0 * u_p[2].y;\n"
	"        X = mod(X, 2.0 * pwd); Y = mod(Y, 2.0 * phd);\n"
	"        float mapid = (X >= pwd ? 1.0 : 0.0) + (Y >= phd ? 2.0 : 0.0);\n"
	"        float pla = mapid < 0.5 ? u_p[3].x : (mapid < 1.5 ? u_p[3].y : (mapid < 2.5 ? u_p[3].z : u_p[3].w));\n"
	"        float xp = mod(X, pwd), yp = mod(Y, phd);\n"
	"        float pgx = floor(xp / 512.0), pgy = floor(yp / 512.0);\n"
	"        float xg = xp - pgx * 512.0, yg = yp - pgy * 512.0;\n"
	"        float pwh = gx_div(512.0, pw);\n"
	"        float tx = floor(gx_div(xg, pw)), ty = floor(gx_div(yg, pw));\n"
	"        float cx = xg - tx * pw, cy = yg - ty * pw;\n"
	"        float pns = u_p[1].x;\n"
	"        float pna = pla + (pwh * pwh * u_p[2].x * pgy + pwh * pwh * pgx + pwh * ty + tx) * pns * 2.0;\n"
	"        if (u_p[11].z > 1.5 && u_p[11].z < 2.5) { o_color = vec4(mod(pna, 256.0), mod(floor(pna / 256.0), 256.0), floor(pna / 65536.0), 255.0) / 255.0; return; }\n"
	"        float bank = floor(floor(mod(floor(pna / 65536.0), 16.0) / exp2(u_p[6].z)) * 0.5);\n"
	"        if (gx_bit(u_p[6].y, bank) < 0.5) return;\n"
	"        float chr, pal, flip, sf, sc;\n"
	"        if (pns < 1.5) {\n"
	"            float t = vram_word(pna), sup = u_p[1].z;\n"
	"            sf = gx_bit(sup, 9.0); sc = gx_bit(sup, 8.0);\n"
	"            pal = cn < 0.5 ? floor(t / 4096.0) + gx_bits(sup, 5.0, 3.0) * 16.0 : gx_bits(t, 12.0, 3.0) * 16.0;\n"
	"            if (u_p[1].w < 0.5) {\n"
	"                flip = gx_bits(t, 10.0, 2.0);\n"
	"                chr = pw < 8.5 ? mod(t, 1024.0) + mod(sup, 32.0) * 1024.0\n"
	"                               : mod(t, 1024.0) * 4.0 + mod(sup, 4.0) + gx_bits(sup, 2.0, 3.0) * 4096.0;\n"
	"            } else {\n"
	"                flip = 0.0;\n"
	"                chr = pw < 8.5 ? mod(t, 4096.0) + gx_bits(sup, 2.0, 3.0) * 4096.0\n"
	"                               : mod(t, 4096.0) * 4.0 + mod(sup, 4.0) + gx_bit(sup, 4.0) * 16384.0;\n"
	"            }\n"
	"        } else {\n"
	"            float t1 = vram_word(pna), t2 = vram_word(pna + 2.0);\n"
	"            chr = mod(t2, 32768.0);\n"
	"            flip = floor(t1 / 16384.0);\n"
	"            pal = cn < 0.5 ? mod(t1, 128.0) : gx_bits(t1, 4.0, 3.0) * 16.0;\n"
	"            sf = gx_bit(t1, 13.0); sc = gx_bit(t1, 12.0);\n"
	"        }\n"
	"        chr = mod(chr, u_p[2].w);\n"
	"        if (u_p[11].z > 2.5 && u_p[11].z < 3.5) { o_color = vec4(mod(chr, 256.0), floor(chr / 256.0), mod(pal, 256.0), floor(pal / 256.0) + 16.0 * flip) / 255.0; return; }\n"
	"        float ca = chr * 32.0;\n"
	"        float cbank = floor(floor(mod(floor(ca / 65536.0), 16.0) / exp2(u_p[6].z)) * 0.5);\n"
	"        if (gx_bit(u_p[6].x, cbank) < 0.5) return;\n"
	"        if (gx_bit(flip, 0.0) > 0.5) cx = pw - 1.0 - cx;\n"
	"        if (gx_bit(flip, 1.0) > 0.5) cy = pw - 1.0 - cy;\n"
	"        float cellbytes = cn < 0.5 ? 32.0 : (cn < 1.5 ? 64.0 : (cn < 3.5 ? 128.0 : 256.0));\n"
	"        base = ca + ((cy >= 8.0 ? 2.0 : 0.0) + (cx >= 8.0 ? 1.0 : 0.0)) * cellbytes;\n"
	"        n = mod(cy, 8.0) * 8.0 + mod(cx, 8.0);\n"
	"        palbase = pal * 16.0; sfunc = sf; scf = sc;\n"
	"        if (u_p[4].x > 0.5 && u_p[4].x < 1.5) prio = floor(prio * 0.5) * 2.0 + sf;\n"
	"    }\n"
	"    float spm = u_p[4].x, scm = u_p[4].y, code = u_p[4].z, live = u_p[7].y;\n"
	"    vec3 rgb;\n"
	"    float cc = 1.0, dot;\n"
	"    if (cn < 2.5) {\n"
	"        if (cn < 0.5) {\n"
	"            float b = vram_byte(base + floor(n * 0.5));\n"
	"            dot = mod(n, 2.0) < 0.5 ? floor(b / 16.0) : mod(b, 16.0);\n"
	"        } else if (cn < 1.5) dot = vram_byte(base + n);\n"
	"        else dot = vram_word(base + n * 2.0);\n"
	"        if (u_p[11].z > 3.5) { o_color = vec4(mod(dot, 256.0), floor(dot / 256.0), mod(base, 256.0), mod(floor(base / 256.0), 256.0)) / 255.0; return; }\n"
	"        if (dot == 0.0 && u_p[0].z > 0.5) return;\n"
	"        float idx = u_p[2].z + (cn < 1.5 ? palbase + dot : (model > 0.5 ? dot : mod(dot, 2048.0)));\n"
	"        vec4 c = cram_color(idx, crow, cmode);\n"
	"        rgb = (model > 0.5 && cmode < 1.5 && idx >= 2048.0) ? vec3(0.0) : c.rgb;\n"	/* Kronos: outside its texture */
	"        if (scm > 0.5) {\n"
	"            if (scm < 1.5) cc = scf;\n"
	"            else if (scm < 2.5) cc = scf > 0.5 ? isprio(code, dot) : 0.0;\n"
	"            else cc = model > 0.5 ? cram_color(idx, live, cmode).a : c.a;\n"
	"        }\n"
	"        if (spm > 1.5) prio = floor(prio * 0.5) * 2.0 + (sfunc > 0.5 ? isprio(code, dot) : 0.0);\n"
	"    } else {\n"
	"        float msb;\n"
	"        if (cn < 3.5) {\n"
	"            dot = vram_word(base + n * 2.0);\n"
	"            msb = floor(dot / 32768.0);\n"
	"            rgb = vec3(gx_bits(dot, 0.0, 5.0), gx_bits(dot, 5.0, 5.0), gx_bits(dot, 10.0, 5.0)) * 8.0;\n"
	"        } else {\n"
	"            float d1 = vram_word(base + n * 4.0), d2 = vram_word(base + n * 4.0 + 2.0);\n"
	"            msb = floor(d1 / 32768.0);\n"
	"            rgb = vec3(mod(d2, 256.0), floor(d2 / 256.0), mod(d1, 256.0));\n"
	"            dot = 0.0;\n"	/* Kronos: Vdp2GetCCOn(ctrl, 0, 0) */
	"        }\n"
	"        if (msb < 0.5 && u_p[0].z > 0.5) return;\n"
	"        if (scm > 0.5 && !(model > 0.5 && u_p[7].z > 0.5 && u_p[7].z < 1.5)) {\n"
	"            if (scm < 1.5) cc = scf;\n"
	"            else if (scm < 2.5) cc = scf > 0.5 ? isprio(code, dot) : 0.0;\n"
	"            else cc = model > 0.5 ? cram_color(0.0, live, cmode).a : msb;\n"	/* Kronos reads colour 0's MSB */
	"        }\n"
	"    }\n"
	/* Kronos-GL: blue LSB = special-CC flag. A whole-vector select: Cemu dropped the blue of the real picture with
	   `if (model) rgb.b = ...` (a predicated single-component write) */
	"    float bm = floor(rgb.b * 0.5) * 2.0 + cc;\n"
	"    rgb = vec3(rgb.r, rgb.g, model > 0.5 ? bm : rgb.b);\n"
	"    o_color = vec4(rgb, 128.0 + 8.0 * cc + prio) / 255.0;\n"
	"}\n";

/* RBG0 layer pass (stage 2): Kronos's rbg_compute.cpp generator as a fragment shader, same float formulas. Output as the
 * NBG passes: colour, alpha = 0 transparent, else 128 + 8 * CC bit + priority.
 * u_c: 0 (bitmap, colour number, transparency on, colour-RAM mode)  1 (pattern-name words 1|2, pattern 1|2 cells,
 *      supplement, aux)  2 (pagewh, pagesize, pattern shift, planew)  3 (bitmap w, bitmap h, bitmap palette, 0)
 *      4 (special priority mode, special CC mode, special code, colour-RAM offset)  5 (RPMD, window mode, window 0|1 or
 *      -1, live colour-RAM row)  6 (priority, model, 0, 0)
 * u_pa[13 p + k], parameter p = A, B: 0 (Xst, Yst, Zst, dXst) 1 (dYst, A, B, C) 2 (D, E, F, Px) 3 (Py, Pz, dx, dy)
 *      4 (Xp, Yp, kx, ky) 5 (coef on, table address, dKAst, dKAx) 6 (coef bytes, coef mode, coef in colour RAM, line coef)
 *      7 (screen over, MaxH, MaxV, over pattern name) 8 (ShiftPaneX, ShiftPaneY, MskH, MskV) 9-12 plane addresses 0-15;
 *      bitmap character address in 7.w
 * u_lines[l] = (colour-RAM row, shown, W0 packed, W1 packed) */
#define UB_RBG "layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_c[8]; vec4 u_pa[26]; vec4 u_lines[256]; };\n"
static const char vs_rbg[] = VS_QUAD(UB_RBG);
static const char fs_rbg[] =
	UB_RBG
	"layout(location = 0) out vec4 o_color;\n"
	FS_VDP2_READ
	"float line;\n"
	"vec4 P(int p, int k) { return u_pa[p * 13 + k]; }\n"
	"float cram_word(float row, float a) {\n"
	"    vec4 v = texelFetch(u_cram, ivec2(int(floor(mod(a, 4096.0) * 0.25)), int(row)), 0);\n"
	"    vec2 hl = mod(a, 4.0) < 2.0 ? v.rg : v.ba;\n"
	"    return gx_byte(hl.x) * 256.0 + gx_byte(hl.y);\n"
	"}\n"
	/* Kronos GetKValue: x = valid, y = k; kx/ky by the coefficient mode */
	"vec2 getk(int p, vec2 pos) {\n"
	"    vec4 c5 = P(p, 5), c6 = P(p, 6);\n"
	"    float kindex = trunc(c5.z * pos.y) + trunc(c5.w * pos.x), live = u_c[5].w;\n"
	"    if (c6.x < 3.0) {\n"
	"        float addr = mod(c5.y + kindex * 2.0, 524288.0), kd;\n"
	"        if (c6.z < 0.5) kd = vram_word(addr);\n"
	"        else { float a = mod(addr, 4096.0); if (u_c[0].w < 1.5 || u_c[0].w > 2.5) a = mod(a, 2048.0) + 2048.0; kd = cram_word(live, a); }\n"
	"        if (kd >= 32768.0) return vec2(0.0);\n"
	"        float v = mod(kd, 16384.0);\n"
	"        if (gx_bit(kd, 14.0) > 0.5) v -= 16384.0;\n"
	"        return vec2(1.0, v / 1024.0);\n"
	"    }\n"
	"    float addr = mod(c5.y + kindex * 4.0, 524288.0), hi, lo;\n"
	"    if (c6.z < 0.5) { hi = vram_word(addr); lo = vram_word(addr + 2.0); }\n"
	"    else { float a = mod(addr, 4096.0); if (u_c[0].w < 1.5 || u_c[0].w > 2.5) a = mod(a, 2048.0) + 2048.0; hi = cram_word(live, a); lo = cram_word(live, a + 2.0); }\n"
	"    if (hi >= 32768.0) return vec2(0.0);\n"
	"    float v = mod(hi, 256.0) * 65536.0 + lo;\n"
	"    if (gx_bit(hi, 7.0) > 0.5) v -= 16777216.0;\n"
	"    return vec2(1.0, v / 65536.0);\n"
	"}\n"
	"float isprio(float code, float d) { return gx_bit(code, floor(mod(d, 16.0) * 0.5)); }\n"
	/* Kronos isWindowInside (rotation parameter window, RPMD 3) */
	"bool win_inside(float x) {\n"
	"    vec4 L = u_lines[int(line)];\n"
	"    float pk = u_c[5].z < 0.5 ? L.z : L.w;\n"
	"    float e = floor(pk / 2048.0), s = pk - e * 2048.0;\n"
	"    if (u_c[5].y > 0.5) { if (pk == 0.0) return false; return x >= s && x <= e; }\n"
	"    if (pk == 0.0) return true;\n"
	"    return x < s || x > e;\n"
	"}\n"
	"void main() {\n"
	"    vec2 p = floor(gl_FragCoord.xy);\n"
	"    line = floor(p.y / u_size.z);\n"
	"    vec4 L = u_lines[int(line)];\n"
	"    o_color = vec4(0.0);\n"
	"    if (L.y < 0.5) return;\n"
	"    vec2 pos = vec2(p.x, line);\n"
	"    float rpmd = u_c[5].x, model = u_c[6].y;\n"
	"    int id = 0;\n"
	"    vec2 kk;\n"
	/* parameter choice and coefficients (prg_rbg_rpmd0/1/2_2w, prg_get_param_mode03) */
	"    if (rpmd < 0.5 || (rpmd > 0.5 && rpmd < 1.5)) {\n"
	"        id = rpmd < 0.5 ? 0 : 1;\n"
	"        kk = P(id, 4).zw;\n"
	"        if (P(id, 5).x > 0.5) {\n"
	"            vec2 k = getk(id, pos);\n"
	"            if (k.x < 0.5) return;\n"
	"            float m = P(id, 6).y;\n"
	"            if (m < 0.5) kk = vec2(k.y); else if (m < 1.5) kk.x = k.y; else if (m < 2.5) kk.y = k.y;\n"
	"        }\n"
	"    } else {\n"
	"        bool b_first = false;\n"
	"        if (rpmd > 2.5) b_first = !win_inside(pos.x);\n"
	"        int a = b_first ? 1 : 0, b = b_first ? 0 : 1;\n"
	"        id = a;\n"
	"        kk = P(a, 4).zw;\n"
	"        if (P(a, 5).x > 0.5) {\n"
	"            vec2 k = getk(a, pos);\n"
	"            if (k.x > 0.5) {\n"
	"                float m = P(a, 6).y;\n"
	"                if (m < 0.5) kk = vec2(k.y); else if (m < 1.5) kk.x = k.y; else if (m < 2.5) kk.y = k.y;\n"
	"            } else {\n"
	"                id = b;\n"
	"                kk = P(b, 4).zw;\n"
	"                if (P(b, 5).x > 0.5) {\n"
	"                    k = getk(b, pos);\n"
	"                    if (k.x < 0.5) return;\n"
	"                    float m = P(b, 6).y;\n"
	"                    if (m < 0.5) kk = vec2(k.y); else if (m < 1.5) kk.x = k.y; else if (m < 2.5) kk.y = k.y;\n"
	"                }\n"
	"            }\n"
	"        }\n"
	"    }\n"
	/* prg_rbg_xy */
	"    vec4 p0 = P(id, 0), p1 = P(id, 1), p2 = P(id, 2), p3 = P(id, 3), p4 = P(id, 4);\n"
	"    float Xsp = p1.y * ((p0.x + p0.w * pos.y) - p2.w) + p1.z * ((p0.y + p1.x * pos.y) - p3.x) + p1.w * (p0.z - p3.y);\n"
	"    float Ysp = p2.x * ((p0.x + p0.w * pos.y) - p2.w) + p2.y * ((p0.y + p1.x * pos.y) - p3.x) + p2.z * (p0.z - p3.y);\n"
	"    float fh = floor(kk.x * (Xsp + p3.z * pos.x) + p4.x);\n"
	"    float fv = floor(kk.y * (Ysp + p3.w * pos.x) + p4.y);\n"
	"    vec4 p7 = P(id, 7), p8 = P(id, 8);\n"
	"    float cn = u_c[0].y, x, y, charaddr, paladdr, flip = 0.0, sfunc = 0.0, scfunc = 0.0, cellw;\n"
	"    if (u_c[0].x > 0.5) {\n"	/* prg_rbg_get_bitmap */
	"        cellw = u_c[3].x;\n"
	"        float ch = u_c[3].y;\n"
	"        if (p7.x < 1.5) { x = mod(fh, cellw); y = mod(fv, ch); }\n"
	"        else {\n"
	"            float mx = p7.x < 2.5 ? cellw : 512.0, my = p7.x < 2.5 ? ch : 512.0;\n"
	"            if (fh < 0.0 || fh > mx || fv < 0.0 || fv > my) return;\n"
	"            x = fh; y = fv;\n"
	"        }\n"
	"        charaddr = p7.w; paladdr = u_c[3].z;\n"
	"    } else {\n"	/* prg_rbg_overmode_repeat, get_patternaddr, get_pattern_data, get_charaddr */
	"        float pn = -1.0;\n"
	"        if (p7.x < 0.5) { x = mod(fh, p7.y); y = mod(fv, p7.z); }\n"
	"        else {\n"
	"            float mx = p7.x < 2.5 ? p7.y : 512.0, my = p7.x < 2.5 ? p7.z : 512.0;\n"
	"            if (fh < 0.0 || fh > mx || fv < 0.0 || fv > my) { if (p7.x < 1.5) pn = p7.w; else return; }\n"
	"            x = fh; y = fv;\n"
	"        }\n"
	"        float plane = floor(x / exp2(p8.x)) + floor(y / exp2(p8.y)) * 4.0;\n"
	"        plane = clamp(plane, 0.0, 15.0);\n"
	"        x = mod(x, p8.z + 1.0); y = mod(y, p8.w + 1.0);\n"
	"        vec4 pa = P(id, 9 + int(floor(plane * 0.25)));\n"
	"        float pq = mod(plane, 4.0);\n"
	"        float addr = pq < 0.5 ? pa.x : (pq < 1.5 ? pa.y : (pq < 2.5 ? pa.z : pa.w));\n"
	"        vec4 c1 = u_c[1], c2 = u_c[2];\n"
	"        float ps = exp2(c2.z);\n"
	"        addr += (floor(y / 512.0) * c2.y * c2.w + floor(x / 512.0) * c2.y + floor(gx_div(mod(y, 512.0), ps)) * c2.x +\n"
	"                 floor(gx_div(mod(x, 512.0), ps))) * (c1.x < 1.5 ? 2.0 : 4.0);\n"
	"        addr = mod(addr, 524288.0);\n"
	"        float supp = c1.z;\n"
	"        if (c1.x < 1.5) {\n"
	"            sfunc = gx_bit(supp, 9.0); scfunc = gx_bit(supp, 8.0);\n"
	"            if (pn < 0.0) pn = vram_word(addr);\n"
	"            paladdr = cn < 0.5 ? floor(pn / 4096.0) + gx_bits(supp, 5.0, 3.0) * 16.0 : gx_bits(pn, 12.0, 3.0) * 16.0;\n"
	"            if (c1.w < 0.5) {\n"
	"                flip = gx_bits(pn, 10.0, 2.0);\n"
	"                charaddr = c1.y < 1.5 ? mod(pn, 1024.0) + mod(supp, 32.0) * 1024.0\n"
	"                                      : mod(pn, 1024.0) * 4.0 + mod(supp, 4.0) + gx_bits(supp, 2.0, 3.0) * 4096.0;\n"
	"            } else {\n"
	"                charaddr = c1.y < 1.5 ? mod(pn, 4096.0) + gx_bits(supp, 2.0, 3.0) * 4096.0\n"
	"                                      : mod(pn, 4096.0) * 4.0 + mod(supp, 4.0) + gx_bit(supp, 4.0) * 16384.0;\n"
	"            }\n"
	"        } else {\n"
	"            float t1 = vram_word(addr), t2 = vram_word(addr + 2.0);\n"
	"            flip = floor(t1 / 16384.0);\n"
	"            paladdr = cn < 0.5 ? mod(t1, 128.0) : gx_bits(t1, 4.0, 3.0) * 16.0;\n"
	"            sfunc = gx_bit(t1, 13.0); scfunc = gx_bit(t1, 12.0);\n"
	"            charaddr = t2;\n"
	"        }\n"
	"        charaddr = mod(charaddr, 16384.0) * 32.0;\n"
	"        cellw = 8.0;\n"
	"        if (c1.y < 1.5) {\n"
	"            x = mod(x, 8.0); y = mod(y, 8.0);\n"
	"            if (gx_bit(flip, 1.0) > 0.5) y = 7.0 - y;\n"
	"            if (gx_bit(flip, 0.0) > 0.5) x = 7.0 - x;\n"
	"        } else if (flip > 0.5) {\n"
	"            y = mod(y, 16.0);\n"
	"            if (gx_bit(flip, 1.0) > 0.5) { if (y < 8.0) y = 8.0 - 1.0 - y + 16.0; else y = 16.0 - 1.0 - y; }\n"
	"            else if (y >= 8.0) y += 8.0;\n"
	"            if (gx_bit(flip, 0.0) > 0.5) { if (mod(x, 16.0) < 8.0) y += 8.0; x = 7.0 - mod(x, 8.0); }\n"
	"            else if (mod(x, 16.0) >= 8.0) { y += 8.0; x = mod(x, 8.0); }\n"
	"            else x = mod(x, 8.0);\n"
	"        } else {\n"
	"            y = mod(y, 16.0);\n"
	"            if (y >= 8.0) y += 8.0;\n"
	"            if (mod(x, 16.0) >= 8.0) y += 8.0;\n"
	"            x = mod(x, 8.0);\n"
	"        }\n"
	"    }\n"
	/* prg_rbg_getcolor_* */
	"    float transp = u_c[0].z, coff = u_c[4].w, crow = L.x, cmode = u_c[0].w;\n"
	"    float prio = u_c[6].x, cc = 1.0, dot = 0.0, idx = 0.0;\n"
	"    float spm = u_c[4].x, scm = u_c[4].y, code = u_c[4].z;\n"
	"    vec3 rgb;\n"
	"    bool rgbmode = cn > 2.5;\n"
	"    if (!rgbmode) {\n"
	"        if (cn < 0.5) {\n"
	"            float b = vram_byte(charaddr + floor((y * cellw + x) * 0.5));\n"
	"            dot = mod(x, 2.0) < 0.5 ? floor(b / 16.0) : mod(b, 16.0);\n"
	"            if (dot == 0.0 && transp > 0.5) return;\n"
	"            idx = coff + paladdr * 16.0 + dot;\n"
	"        } else if (cn < 1.5) {\n"
	"            dot = vram_byte(charaddr + y * cellw + x);\n"
	"            if (dot == 0.0 && transp > 0.5) return;\n"
	"            idx = coff + paladdr * 16.0 + dot;\n"
	"        } else {\n"
	"            dot = vram_word(mod(charaddr + (y * cellw + x) * 2.0, 524288.0));\n"
	"            if (dot == 0.0 && transp > 0.5) return;\n"
	"            idx = coff + dot;\n"
	"        }\n"
	"        if (spm > 1.5 && spm < 2.5) prio = floor(prio * 0.5) * 2.0 + (sfunc > 0.5 ? isprio(code, dot) : 0.0);\n"
	"        else if (spm > 0.5 && spm < 1.5) prio = floor(prio * 0.5) * 2.0 + sfunc;\n"
	"        vec4 c = cram_color(idx, crow, cmode);\n"
	"        rgb = c.rgb;\n"
	"        if (scm > 0.5) {\n"
	"            if (scm < 1.5) cc = scfunc;\n"
	"            else if (scm < 2.5) cc = scfunc < 0.5 ? 0.0 : isprio(code, dot);\n"
	"            else cc = cram_color(idx, u_c[5].w, cmode).a;\n"
	"        }\n"
	"    } else {\n"
	"        float msb;\n"
	"        if (cn < 3.5) {\n"
	"            dot = vram_word(mod(charaddr + (y * cellw + x) * 2.0, 524288.0));\n"
	"            msb = floor(dot / 32768.0);\n"
	"            rgb = vec3(gx_bits(dot, 0.0, 5.0), gx_bits(dot, 5.0, 5.0), gx_bits(dot, 10.0, 5.0)) * 8.0;\n"
	"        } else {\n"
	"            float a = mod(charaddr + (y * cellw + x) * 4.0, 524288.0);\n"
	"            float d1 = vram_word(a), d2 = vram_word(a + 2.0);\n"
	"            msb = floor(d1 / 32768.0);\n"
	"            rgb = vec3(mod(d2, 256.0), floor(d2 / 256.0), mod(d1, 256.0));\n"
	"            dot = d2;\n"
	"        }\n"
	"        if (msb < 0.5 && transp > 0.5) return;\n"
	"        if (scm > 0.5) {\n"
	"            if (scm < 1.5) cc = scfunc;\n"
	"            else if (scm < 2.5) cc = scfunc < 0.5 ? 0.0 : isprio(code, dot);\n"
	"            else cc = cram_color(0.0, u_c[5].w, cmode).a;\n"
	"        }\n"
	"    }\n"
	"    float bm = floor(rgb.b * 0.5) * 2.0 + cc;\n"
	"    rgb = vec3(rgb.r, rgb.g, model > 0.5 ? bm : rgb.b);\n"
	"    o_color = vec4(rgb, 128.0 + 8.0 * cc + prio) / 255.0;\n"
	"}\n";

/* compose. u_size = (w, h, rep, model); u_lay[k] = (NBG k drawn, CC mode 1 none / 2 add / 3 ratio of top / 4 ratio of
 * second, RGB format, line colour insertion); u_win = window bits per NBG (1 W0 on, 2 W0 outside, 4 W1 on, 8 W1 outside,
 * 16 sprite window on, 32 sprite window outside, 64 AND); u_misc = (display on, extended CC, colour-RAM mode, line
 * colour screen CC mode); u_misc2 = (CC window bits, sprite window in use, RBG0 window bits, debug stage output).
 * Line table (u_ctab, 16 bytes per line and row): row 0 = back r g b a, line colour r g b a, W0 start/end, W1
 * start/end (16-bit little-endian); row 1 = colour offsets of back, NBG0, NBG1, NBG2; row 2 = NBG3 offset, NBG0-3 CC
 * ratios. Alpha bytes of back/line colour: ((31 - ratio) << 3) | 1 (Kronos's). Offsets: model = Kronos's byte
 * 128 + off/2 (decoded (t - 0.5) * 2), real = low byte + sign bits in alpha.
 * Sprite (Kronos's getVDP1PixelCode / getFB / VDP2_SPRITE_SCREN_SETUP, common_glshader.c): the VDP1 read frame
 * (u_fb, raw codes in b/a) decoded per pixel: u_spr[0] = (on, sprite type, code reader 0 16-bit / 1 16-bit type on an
 * 8-bit framebuffer / 2-3 8-bit, SPCLMD), u_spr[1] = (CC condition 0 off / 1-4 SPCCCS + 1, CC mode 0-3 (cc_mode - 1),
 * sprite window in use, transparent shadow), u_spr[2] = (sprite's own window bits, line colour insertion, SDCTL NBG0-3
 * bits, colour-data bits of the type), u_spr[3] = (priority shift, bits, CC shift, bits), u_spr[4] = (framebuffer x per
 * dot, output rows per framebuffer row, cmp_spr output 0 attributes / 1 colour). Row 3 = sprite priorities S0-S7, CC
 * ratios S0-S7; row 4 = sprite colour offset, colour-RAM row (16-bit), CRAOFB sprite bits, SPCCN. On equal priority the
 * sprite comes first, then RBG0, then NBG0..NBG3.
 *
 * Passes (2026-12-07; the single uber-shader with its 7 x 6 priority loop, unrolled by CafeGLSL to ~6000 ALU in nested
 * branches, was mis-run in Cemu in single colour lanes): short straight-line programs, results between them as bytes.
 *  1. cmp_spr (two draws): the sprite dot. t_spa: r = shown + 2 priority + 16 normal shadow + 32 MSB shadow + 64 dot 0
 *     + 128 sprite-window bit, g = RGB dot; t_spc: rgb = colour, a = CC ratio + 32 (CC mode - 1).
 *  2. cmp_sel: each screen's priority (opaque, its window), the sprite's shadow rules, the first three screens by a
 *     sort key (priority * 8 + 7 - order: no loop) and the four colour slots of the blend. t_sel: r = top + 16 second,
 *     g = third + 16 fourth (0 sprite, 1 RBG0, 2-5 NBG0-3, 6 back, 7 line colour, 8 none), b = shadow + 2 sprite halved
 *     + 4 line colour inserted + 8 CC window + 16 sprite RGB.
 *  3. cmp_blend (a real and a model program): each slot's colour / ratio / mode as a sum of 0/1-weighted candidates,
 *     then colour calculation and the top screen's colour offset (the former uber-shader's tail, same arithmetic). */
#define CMP_COMMON \
	"layout(location = 0) out vec4 o_color;\n" \
	"float line;\n" \
	"vec4 ctab(int row, int slot) { return texelFetch(u_ctab, ivec2(int(line) * 4 + slot, row), 0); }\n"
#define CMP_WINDOW \
	"vec4 win_of() {\n" \
	"    vec4 w0 = ctab(0, 2), w1 = ctab(0, 3);\n" \
	"    return vec4(gx_byte(w0.r) + 256.0 * gx_byte(w0.g), gx_byte(w0.b) + 256.0 * gx_byte(w0.a),\n" \
	"                gx_byte(w1.r) + 256.0 * gx_byte(w1.g), gx_byte(w1.b) + 256.0 * gx_byte(w1.a));\n" \
	"}\n" \
	/* Kronos inNormalWindow0/1: true = in the window area */ \
	"bool in_nw(float outside, float pos, float s, float e) {\n" \
	"    bool inr = s <= e && pos >= s && pos <= e;\n" \
	"    return outside > 0.5 ? !inr : inr;\n" \
	"}\n" \
	/* Kronos's window test, AND / OR of W0, W1 and the sprite window (inSpriteWindow: spw = the dot's window bit) */ \
	"bool in_window(float b, float pos, vec4 w, bool spw) {\n" \
	"    bool w0 = gx_bit(b, 0.0) > 0.5, w1 = gx_bit(b, 2.0) > 0.5, ws = gx_bit(b, 4.0) > 0.5 && u_misc2.y > 0.5;\n" \
	"    bool sw = gx_bit(b, 5.0) > 0.5 ? !spw : spw;\n" \
	"    bool n0 = in_nw(gx_bit(b, 1.0), pos, w.x, w.y), n1 = in_nw(gx_bit(b, 3.0), pos, w.z, w.w);\n" \
	"    bool va = (w0 || w1 || ws) && (!w0 || n0) && (!w1 || n1) && (!ws || !sw);\n" \
	"    bool vo = (w0 && n0) || (w1 && n1) || (ws && sw);\n" \
	"    return gx_bit(b, 6.0) > 0.5 ? va : vo;\n" \
	"}\n"

static const char fs_cmp_spr[] =
	UB_COMPOSE
	"layout(binding = 0) uniform sampler2D u_fb;\n"
	"layout(binding = 1) uniform sampler2D u_ctab;\n"
	"layout(binding = 2) uniform sampler2D u_cram;\n"
	CMP_COMMON CMP_WINDOW
	"float pick(vec4 v, float c) { return c < 0.5 ? v.r : (c < 1.5 ? v.g : (c < 2.5 ? v.b : v.a)); }\n"
	/* colour RAM entry -> rgb 0-255 and its MSB (the layer pass's cram_color) */
	"vec4 cram_c(float idx, float row, float mode) {\n"
	"    if (mode < 1.5) {\n"
	"        idx = mod(idx, 2048.0);\n"
	"        float t = floor(idx * 0.5);\n"
	"        vec4 v = texelFetch(u_cram, ivec2(int(t), int(row)), 0);\n"
	"        vec2 hl = (idx - t * 2.0) < 0.5 ? v.rg : v.ba;\n"
	"        float w = gx_byte(hl.x) * 256.0 + gx_byte(hl.y);\n"
	"        return vec4(gx_bits(w, 0.0, 5.0) * 8.0, gx_bits(w, 5.0, 5.0) * 8.0, gx_bits(w, 10.0, 5.0) * 8.0,\n"
	"                    gx_bit(w, 15.0));\n"
	"    }\n"
	"    idx = mod(idx, 1024.0);\n"
	"    vec4 v = texelFetch(u_cram, ivec2(int(idx), int(row)), 0);\n"
	"    return vec4(gx_byte(v.a), gx_byte(v.b), gx_byte(v.g), floor(gx_byte(v.r) / 128.0));\n"
	"}\n"
	"void main() {\n"
	"    ivec2 ip = ivec2(floor(gl_FragCoord.xy));\n"
	"    line = floor(float(ip.y) / u_size.z);\n"
	"    float pos = float(ip.x);\n"
	"    vec4 win = win_of();\n"
	/* the sprite: its code from the VDP1 read frame (Kronos getVDP1PixelCode with the type's getCode), priority and
	   CC ratio by register, colour from colour RAM (palette) or the code (RGB), CC condition (fbmode/vdp1mode) */
	"    bool sv = false, srgb = false, sns = false, smsb = false, spw = false;\n"
	"    float sdot = 0.0, sprio = 0.0, sratio = 0.0, smode = 1.0;\n"
	"    vec3 scol = vec3(0.0);\n"
	"    if (u_spr[0].x > 0.5) {\n"
	"        ivec2 fc = ivec2(int(floor(pos * u_spr[4].x)), int(floor(float(ip.y) / u_spr[4].y)));\n"
	"        vec4 ft = texelFetch(u_fb, fc, 0);\n"
	"        float hi = gx_byte(ft.b), lo = gx_byte(ft.a), type = u_spr[0].y, cv = u_spr[0].z, code;\n"
	"        if (type > 7.5) {\n"
	"            if (mod(float(fc.x), 2.0) > 0.5 && hi >= 128.0 && lo < 128.0) lo += 128.0;\n"
	"            sv = lo != 0.0;\n"
	"            code = lo;\n"
	"        } else {\n"
	"            sv = lo != 0.0 || hi != 0.0;\n"
	"            code = cv < 0.5 ? hi * 256.0 + lo : (cv < 1.5 ? lo + 65280.0 : lo);\n"
	"        }\n"
	"        float pi = 0.0, ci = 0.0;\n"
	"        bool b15 = code >= 32768.0, mt = type > 1.5 && type < 7.5;\n"
	"        if (type < 7.5 && u_spr[0].w > 0.5 && b15) {\n"
	"            srgb = true;\n"
	"            if (mt && u_spr[1].z > 0.5 && code == 32768.0) sv = false;\n"
	"            scol = vec3(mod(code, 32.0), gx_bits(code, 5.0, 5.0), gx_bits(code, 10.0, 5.0)) * 8.0 / 255.0;\n"
	"        } else {\n"
	"            if (u_spr[3].y > 0.5) pi = gx_bits(code, u_spr[3].x, u_spr[3].y);\n"
	"            if (u_spr[3].w > 0.5) ci = gx_bits(code, u_spr[3].z, u_spr[3].w);\n"
	"            if (mt) {\n"
	"                if (u_spr[1].z > 0.5) { spw = b15; if (code == 32768.0) sv = false; }\n"
	"                else smsb = b15;\n"
	"            }\n"
	"            float dm = exp2(u_spr[2].w);\n"
	"            sdot = mod(code, dm);\n"
	"            sns = sdot == dm - 2.0;\n"
	"        }\n"
	"        if (sv) {\n"
	"            vec4 s4 = ctab(4, 1);\n"
	"            sprio = gx_byte(pick(pi < 3.5 ? ctab(3, 0) : ctab(3, 1), mod(pi, 4.0)));\n"
	"            sratio = gx_byte(pick(ci < 3.5 ? ctab(3, 2) : ctab(3, 3), mod(ci, 4.0)));\n"
	"            float msb = 1.0;\n"
	"            if (!srgb) {\n"
	"                if (sdot != 0.0 || sprio != 0.0) {\n"
	"                    float off = gx_byte(s4.b) * 256.0;\n"
	"                    if (u_misc.z < 0.5 || u_misc.z > 1.5) off = mod(off, 1024.0);\n"
	"                    vec4 cc = cram_c(sdot + off, gx_byte(s4.r) + 256.0 * gx_byte(s4.g), u_misc.z);\n"
	"                    scol = cc.rgb / 255.0;\n"
	"                    msb = cc.a;\n"
	"                } else msb = 0.0;\n"
	"            }\n"
	"            float cond = u_spr[1].x, sn = gx_byte(s4.a);\n"
	"            bool ok = cond < 1.5 ? sprio <= sn : (cond < 2.5 ? sprio == sn : (cond < 3.5 ? sprio >= sn : msb > 0.5));\n"
	"            smode = cond < 0.5 ? 1.0 : (ok ? u_spr[1].y + 1.0 : 5.0);\n"
	"            if (u_spr[2].x > 0.5 && in_window(u_spr[2].x, pos, win, spw)) sv = false;\n"	/* inTransparentWindow(6) */
	"        }\n"
	"    }\n"
	"    if (u_spr[4].z < 0.5) {\n"
	"        float f = (sv ? 1.0 : 0.0) + 2.0 * sprio + (sns ? 16.0 : 0.0) + (smsb ? 32.0 : 0.0) +\n"
	"                  (sdot == 0.0 ? 64.0 : 0.0) + (spw ? 128.0 : 0.0);\n"
	"        o_color = vec4(f, srgb ? 1.0 : 0.0, 0.0, 0.0) / 255.0;\n"
	"    } else o_color = vec4(scol, (sratio + 32.0 * (smode - 1.0)) / 255.0);\n"
	"}\n";

static const char fs_cmp_sel[] =
	UB_COMPOSE
	"layout(binding = 0) uniform sampler2D u_l0;\n"
	"layout(binding = 1) uniform sampler2D u_l1;\n"
	"layout(binding = 2) uniform sampler2D u_l2;\n"
	"layout(binding = 3) uniform sampler2D u_l3;\n"
	"layout(binding = 4) uniform sampler2D u_ctab;\n"
	"layout(binding = 5) uniform sampler2D u_spa;\n"
	"layout(binding = 6) uniform sampler2D u_l4;\n"
	CMP_COMMON CMP_WINDOW
	/* a screen's priority at the dot: 0 = not shown (off, transparent, hidden by its window) */
	"float lay_q(vec4 t, float on, float wb, float pos, vec4 win, bool spw) {\n"
	"    float a = gx_byte(t.a);\n"
	"    return (on < 0.5 || a < 128.0 || (wb > 0.5 && in_window(wb, pos, win, spw))) ? 0.0 : mod(a, 8.0);\n"
	"}\n"
	/* sort key: priority first, then the order sprite (0), RBG0 (1), NBG0-3 (2-5); 0 = not shown */
	"float key(float q, float ord) { return q > 0.5 ? q * 8.0 + 7.0 - ord : 0.0; }\n"
	"float below(float k, float m) { return k < m ? k : 0.0; }\n"
	"float idx(float m) { return m < 0.5 ? 8.0 : 7.0 - mod(m, 8.0); }\n"
	"void main() {\n"
	"    ivec2 ip = ivec2(floor(gl_FragCoord.xy));\n"
	"    line = floor(float(ip.y) / u_size.z);\n"
	"    float pos = float(ip.x);\n"
	"    vec4 win = win_of();\n"
	"    vec4 sa = texelFetch(u_spa, ip, 0);\n"
	"    float fl = gx_byte(sa.r), srgb = gx_byte(sa.g);\n"
	"    bool sv = gx_bit(fl, 0.0) > 0.5, sns = gx_bit(fl, 4.0) > 0.5, smsb = gx_bit(fl, 5.0) > 0.5;\n"
	"    bool sdz = gx_bit(fl, 6.0) > 0.5, spw = gx_bit(fl, 7.0) > 0.5;\n"
	"    float qs = sv ? gx_bits(fl, 1.0, 3.0) : 0.0;\n"
	"    float q4 = lay_q(texelFetch(u_l4, ip, 0), u_rbg.x, u_misc2.z, pos, win, spw);\n"
	"    float q0 = lay_q(texelFetch(u_l0, ip, 0), u_lay[0].x, u_win.x, pos, win, spw);\n"
	"    float q1 = lay_q(texelFetch(u_l1, ip, 0), u_lay[1].x, u_win.y, pos, win, spw);\n"
	"    float q2 = lay_q(texelFetch(u_l2, ip, 0), u_lay[2].x, u_win.z, pos, win, spw);\n"
	"    float q3 = lay_q(texelFetch(u_l3, ip, 0), u_lay[3].x, u_win.w, pos, win, spw);\n"
	/* shadow as Kronos's COMMON_GET_PRIORITY_SCREEN_FB: a normal-shadow sprite dot on top is not shown and halves
	   the screens below that have shadow enabled (SDCTL); an MSB-shadow dot does the same and, with a colour code, is
	   shown at half brightness; lower down both are skipped (the MSB one only as transparent shadow) */
	"    bool first = qs > 0.5 && qs >= max(max(q4, q0), max(max(q1, q2), q3));\n"
	"    bool ts = u_spr[1].w > 0.5;\n"
	"    bool drop = sns || (smsb && sdz && (first || ts));\n"
	"    float shp = first ? (sns ? 1.0 : (smsb ? (sdz ? u_spr[1].w : 1.0) : 0.0)) : 0.0;\n"
	"    float shalf = (first && !sns && smsb && !sdz) ? 1.0 : 0.0;\n"
	"    float ks = drop ? 0.0 : key(qs, 0.0), kr = key(q4, 1.0);\n"
	"    float k0 = key(q0, 2.0), k1 = key(q1, 3.0), k2 = key(q2, 4.0), k3 = key(q3, 5.0);\n"
	"    float m1 = max(max(max(ks, kr), max(k0, k1)), max(k2, k3));\n"
	"    float m2 = max(max(max(below(ks, m1), below(kr, m1)), max(below(k0, m1), below(k1, m1))),\n"
	"                   max(below(k2, m1), below(k3, m1)));\n"
	"    float m3 = max(max(max(below(ks, m2), below(kr, m2)), max(below(k0, m2), below(k1, m2))),\n"
	"                   max(below(k2, m2), below(k3, m2)));\n"
	"    float i1 = idx(m1), i2 = idx(m2), i3 = idx(m3);\n"
	"    float ln = i1 < 0.5 ? u_spr[2].y : (i1 < 1.5 ? u_rbg.w : (i1 < 2.5 ? u_lay[0].w :\n"
	"               (i1 < 3.5 ? u_lay[1].w : (i1 < 4.5 ? u_lay[2].w : u_lay[3].w))));\n"
	"    bool lncl = m1 > 0.5 && ln > 0.5;\n"
	"    float n = (m1 > 0.5 ? 1.0 : 0.0) + (m2 > 0.5 ? 1.0 : 0.0) + (m3 > 0.5 ? 1.0 : 0.0);\n"
	/* slots: [S0, line colour if inserted, S1, S2, back] up to the back screen; with line colour only S1 follows */
	"    float st = n > 0.5 ? i1 : 6.0;\n"
	"    float ss = lncl ? 7.0 : (n > 1.5 ? i2 : (n > 0.5 ? 6.0 : 8.0));\n"
	"    float sh = lncl ? (n > 1.5 ? i2 : 6.0) : (n > 2.5 ? i3 : (n > 1.5 ? 6.0 : 8.0));\n"
	"    float sf = lncl ? (n > 1.5 ? 6.0 : 8.0) : (n > 2.5 ? 6.0 : 8.0);\n"
	"    bool ccwin = u_misc2.x > 0.5 && in_window(u_misc2.x, pos, win, spw);\n"
	"    float fb = shp + 2.0 * shalf + (lncl ? 4.0 : 0.0) + (ccwin ? 8.0 : 0.0) + (srgb > 0.5 ? 16.0 : 0.0);\n"
	"    o_color = vec4(st + 16.0 * ss, sh + 16.0 * sf, fb, 255.0) / 255.0;\n"
	"}\n";

#define FS_CMP_BLEND \
	UB_COMPOSE \
	"layout(binding = 0) uniform sampler2D u_atl;\n" \
	"layout(binding = 1) uniform sampler2D u_ctab;\n" \
	"layout(binding = 2) uniform sampler2D u_sel;\n" \
	CMP_COMMON \
	"float idiv3(float n) {\n" \
	"    float q = floor(gx_div(n, 3.0));\n" \
	"    q -= step(n + 0.5, q * 3.0);\n" \
	"    return q + step((q + 1.0) * 3.0, n + 0.5);\n" \
	"}\n" \
	"float cc_chan(float t, float s, float h, float f, vec4 k) {\n"	/* one channel of the real-path CC; k = (ext, ext3, ext4, ratio) */ \
	"    float sx = floor((s + h) * 0.5);\n" \
	"    sx = mix(sx, idiv3(2.0 * s + h), k.y);\n" \
	"    sx = mix(sx, floor((2.0 * s + h + f) * 0.25), k.z);\n" \
	"    float s2 = mix(s, sx, k.x);\n" \
	"    return floor((t * (31.0 - k.w) + s2 * (k.w + 1.0)) / 32.0);\n" \
	"}\n" \
	"float add_chan(float t, float s, float h, float f, vec4 k) {\n" \
	"    float sx = floor((s + h) * 0.5);\n" \
	"    sx = mix(sx, idiv3(2.0 * s + h), k.y);\n" \
	"    sx = mix(sx, floor((2.0 * s + h + f) * 0.25), k.z);\n" \
	"    return min(t + mix(s, sx, k.x), 255.0);\n" \
	"}\n" \
	"float real_chan(float top, float sec, float thi, float fou, vec4 k, float isr, float isa, float o) {\n" \
	"    float T = floor(top * 255.0 + 0.5), S = floor(sec * 255.0 + 0.5), H = floor(thi * 255.0 + 0.5), F = floor(fou * 255.0 + 0.5);\n" \
	"    float c = isr * cc_chan(T, S, H, F, k) + isa * add_chan(T, S, H, F, k) + (1.0 - isr - isa) * (top * 255.0);\n" \
	"    return clamp(c / 255.0 + o, 0.0, 1.0);\n" \
	"}\n" \
	"float pk(vec3 c) { vec3 q = floor(c * 255.0 + 0.5); return q.r * 65536.0 + q.g * 256.0 + q.b; }\n" \
	"vec3 upk(float p) {\n" \
	"    float r = floor(p / 65536.0), g = floor((p - r * 65536.0) / 256.0);\n" \
	"    return vec3(r, g, p - r * 65536.0 - g * 256.0) / 255.0;\n" \
	"}\n" \
	"vec3 offset_of(vec4 t, bool model) {\n" \
	"    if (model) return (t.rgb - vec3(0.5)) * 2.0;\n" \
	"    float s = gx_byte(t.a);\n" \
	"    vec3 sg = vec3(mod(s, 2.0), floor(mod(s, 4.0) * 0.5), step(4.0, s));\n" \
	"    return (floor(t.rgb * 255.0 + 0.5) - 256.0 * sg) / 255.0;\n" \
	"}\n" \
	/* a slot's candidate i (0 sprite, 1 RBG0, 2-5 NBG0-3, 6 back, 7 line colour, 8 none): its texel from the atlas \
	   (region i), its CC ratio from line-table rows 5-7, its constants from u_cand[2 i] = (CC mode, RGB, shadow \
	   enable, special CC applies) and u_cand[2 i + 1] = (offset row, offset slot); the sprite's ratio, mode and RGB \
	   flag are per dot (atlas alpha, selection flags). Coordinates are computed, values are never selected. */ \
	"ivec2 g_ip;\n" \
	"vec4 cand(float i) { return texelFetch(u_atl, ivec2(g_ip.x, g_ip.y + int(i) * int(u_size.y)), 0); }\n" \
	"float rat(float i) { return gx_byte(texelFetch(u_ctab, ivec2(int(line) * 4 + int(mod(i, 4.0)), 5 + int(floor(i / 4.0))), 0).r); }\n" \
	/* packed colour (one exact float), halved by a shadow (screens with their SDCTL bit) or the MSB-shadow sprite on \
	   top; the sprite's colour goes through upk as before */ \
	"float slot_p(vec4 t, float i, float w0, float shp, float shalf) {\n" \
	"    float h = 1.0 - 0.5 * (shp * u_cand[int(i) * 2].z + shalf * w0);\n" \
	"    return w0 * pk(upk(pk(t.rgb)) * h) + (1.0 - w0) * pk(t.rgb * h);\n" \
	"}\n" \
	"float slot_r(vec4 t, float i, float w0) { return w0 * mod(gx_byte(t.a), 32.0) + (1.0 - w0) * rat(i); }\n" \
	"float slot_m(vec4 t, float i, float w0) { return w0 * (floor(gx_byte(t.a) / 32.0) + 1.0) + (1.0 - w0) * u_cand[int(i) * 2].x; }\n" \
	"float slot_g(float i, float w0, float srgb) { return w0 * srgb + (1.0 - w0) * u_cand[int(i) * 2].y; }\n" \
	"void main() {\n" \
	"    ivec2 ip = ivec2(floor(gl_FragCoord.xy));\n" \
	"    g_ip = ip;\n" \
	"    line = floor(float(ip.y) / u_size.z);\n" \
	"    vec4 sl = texelFetch(u_sel, ip, 0);\n" \
	"    float s0 = gx_byte(sl.r), s1 = gx_byte(sl.g), fl = gx_byte(sl.b);\n" \
	"    float it = mod(s0, 16.0), isc = floor(s0 / 16.0), ith = mod(s1, 16.0), ifo = floor(s1 / 16.0);\n" \
	"    float shp = gx_bit(fl, 0.0), shalf = gx_bit(fl, 1.0);\n" \
	"    bool lncl = gx_bit(fl, 2.0) > 0.5;\n" \
	"    bool ccwin = gx_bit(fl, 3.0) > 0.5;\n" \
	"    float srgb = gx_bit(fl, 4.0);\n" \
	"    vec4 ta = cand(it), tb = cand(isc), tc = cand(ith), td = cand(ifo);\n" \
	"    float wa = max(1.0 - it, 0.0), wb = max(1.0 - isc, 0.0), wc = max(1.0 - ith, 0.0), wd = max(1.0 - ifo, 0.0);\n" \
	"    float ptop = slot_p(ta, it, wa, shp, shalf), psec = slot_p(tb, isc, wb, shp, shalf);\n" \
	"    float pthi = slot_p(tc, ith, wc, shp, shalf), pfou = slot_p(td, ifo, wd, shp, shalf);\n" \
	/* special CC off on the top screen's dot (special CC bit 3 of an NBG/RBG0 texel clear) */ \
	"    float xs = u_cand[int(it) * 2].w * (1.0 - gx_bit(gx_byte(ta.a), 3.0));\n" \
	"    float rtop = (1.0 - xs) * slot_r(ta, it, wa), rsec = slot_r(tb, isc, wb), rthi = slot_r(tc, ith, wc);\n" \
	"    float mtop = mix(slot_m(ta, it, wa), 1.0, xs), msec = slot_m(tb, isc, wb), mthi = slot_m(tc, ith, wc);\n" \
	"    float gthi = slot_g(ith, wc, srgb), gfou = slot_g(ifo, wd, srgb);\n" \
	"    vec4 ob = u_cand[int(it) * 2 + 1];\n" \
	"    vec3 ctop = upk(ptop), csec = upk(psec), cthi = upk(pthi), cfou = upk(pfou);\n" \
	"    vec4 otop = texelFetch(u_ctab, ivec2(int(line) * 4 + int(ob.y), int(ob.x)), 0);\n"

/* the model picture's tail: Kronos's normalised float sequence */
static const char fs_cmp_blend_model[] =
	FS_CMP_BLEND
	/* no branches: the choices as 0/1 weights (exactly one is 1, so the sums are the chosen value) */
	"    float atop = gx_div(31.0 - rtop, 31.0), asec = gx_div(31.0 - rsec, 31.0);\n"
	"    float lc = lncl ? 1.0 : 0.0, cw = ccwin ? 1.0 : 0.0;\n"
	"    float ex = step(0.5, u_misc.y), m2 = step(0.5, u_misc.z), sm = step(1.5, msec), st = step(1.5, mthi);\n"
	"    float b0 = ex * (1.0 - m2) * sm, b2 = ex * m2 * step(0.5, gthi) * sm;\n"
	"    float wt = b0 * lc * st, wq = b2 * lc * step(0.5, gfou) * st;\n"
	"    float wh = (b0 - wt) + (b2 - wq), ws = 1.0 - wh - wt - wq;\n"
	"    vec3 s2 = ws * csec + wh * (0.5 * csec + 0.5 * cthi) + wt * (0.66666 * csec + 0.33334 * cthi) +\n"
	"              wq * (0.5 * csec + 0.25 * cthi + 0.25 * cfou);\n"
	"    float v2 = step(1.5, mtop) * (1.0 - step(4.5, mtop)), u3 = step(2.5, mtop), u4 = step(3.5, mtop);\n"
	"    float w2 = v2 * (1.0 - u3), w3 = v2 * u3 * (1.0 - u4), w4 = v2 * u4, w1 = 1.0 - v2;\n"
	"    vec3 trgb = (w1 + w2) * ctop + w3 * (ctop * atop) + w4 * (ctop * asec);\n"
	"    float tal = w1 + w3 * atop + w4 * asec;\n"
	"    vec3 fcc = clamp(trgb + (1.0 - tal) * s2, vec3(0.0), vec3(1.0));\n"
	"    vec3 fin = cw * ctop + (1.0 - cw) * fcc;\n"
	"    fin = clamp(fin + offset_of(otop, true), vec3(0.0), vec3(1.0));\n"
	"    o_color = vec4(fin * u_misc.x, 1.0);\n"
	"}\n";

/* the real picture's tail: integers, per channel as scalars (Cemu mixed up lanes of vec3 forms); debug stage output
   (gxinv bits 12-15): 1 top colour, 2 second, 4 CC result without the offset, 5 offset texel */
static const char fs_cmp_blend_real[] =
	FS_CMP_BLEND
	/* no branches: every condition is a 0/1 factor (Cemu skipped the CC branch of the branched form) */
	"    float on = (1.0 - (ccwin ? 1.0 : 0.0)) * step(1.5, mtop) * (1.0 - step(4.5, mtop));\n"
	"    float lc = lncl ? 1.0 : 0.0, cm2 = step(0.5, u_misc.z);\n"
	"    float ex = step(0.5, u_misc.y) * step(1.5, msec);\n"	/* extended CC: second blended with third (and fourth) */
	"    float e3 = (1.0 - cm2) * lc * step(1.5, mthi);\n"
	"    float e4 = cm2 * step(0.5, gthi) * lc * step(0.5, gfou) * step(1.5, mthi);\n"
	"    float eh = max(1.0 - cm2, step(0.5, gthi));\n"
	"    float t3 = 1.0 - step(3.5, mtop);\n"
	"    vec4 k = on * vec4(ex * eh, e3, e4, t3 * rtop + (1.0 - t3) * rsec);\n"
	"    float isr = on * step(2.5, mtop), isa = on - isr;\n"	/* ratio / addition */
	"    float dz = (u_misc2.w > 3.5 && u_misc2.w < 4.5) ? 0.0 : 1.0;\n"
	"    vec3 off = offset_of(otop, false) * dz;\n"
	"    float fr = real_chan(ctop.r, csec.r, cthi.r, cfou.r, k, isr, isa, off.r);\n"
	"    float fg = real_chan(ctop.g, csec.g, cthi.g, cfou.g, k, isr, isa, off.g);\n"
	"    float fb = real_chan(ctop.b, csec.b, cthi.b, cfou.b, k, isr, isa, off.b);\n"
	"    o_color = vec4(fr * u_misc.x, fg * u_misc.x, fb * u_misc.x, 1.0);\n"
	/* debug stage output (gxinv bits 12-15) */
	"    if (u_misc2.w > 0.5 && u_misc2.w < 1.5) o_color = vec4(ctop, 1.0);\n"
	"    if (u_misc2.w > 1.5 && u_misc2.w < 2.5) o_color = vec4(csec, 1.0);\n"
	"    if (u_misc2.w > 4.5 && u_misc2.w < 5.5) o_color = otop;\n"
	"}\n";

#endif
