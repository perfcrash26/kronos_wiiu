/* gxcore prelude: the GLSL text every gxcore program starts with (I10). The same text on both back-ends except
 * GX_Y_SIGN (GX2's viewport puts NDC y = +1 at memory row 0, GL's puts y = -1 there).
 *
 * In GLSL (names keep the gx_ prefix of the Kronos gx layer they come from):
 *   #version 430 core, precision highp float, GX_GX2 or GX_GL defined
 *   vec4 gx_position(vec2 pixel, vec2 target_size)  pixel (0,0) = first byte of the target in memory
 *   float gx_byte(float unorm)                       byte value of a UNORM8 texel: floor(t * 255 + 0.5)
 *   float gx_bits(float x, float shift, float count) bit field of an integer-valued float (exact below 2^24)
 *   float gx_bit(float x, float n)
 *   gx_div(a, b)                                     every division whose rounding matters (Latte: a * RECIP(b));
 *                                                    the GL twin can run it Latte-like (gxc_prelude_set_latte_div)
 * Sources passed to gxcore have no #version line. Offline .gsh files are compiled from prelude + source
 * (lib/shaders/build.sh), so shipped shaders and the GL twin compile the same text. */
#ifndef GXCORE_PRELUDE_H
#define GXCORE_PRELUDE_H
#ifdef __cplusplus
extern "C" {
#endif

enum gxc_prelude_kind { GXC_PRELUDE_GX2 = 0, GXC_PRELUDE_GL = 1 };

/* latte_div (GL only): 0 exact; 1 / 2 = divisions by a reciprocal one ulp low / high (exposes rounding dependence) */
const char *gxc_prelude_text(enum gxc_prelude_kind kind, int latte_div);
/* this build's back-end (GX2 build: GX2 text; otherwise GL, with the Latte mode set below or by env GXC_LATTE_DIV) */
const char *gxc_prelude(void);
void gxc_prelude_set_latte_div(int mode);

#ifdef __cplusplus
}
#endif
#endif
