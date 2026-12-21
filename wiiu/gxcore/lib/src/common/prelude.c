/* gxcore prelude (prelude.h), from Kronos's gx_common.c. Pure text: also built on the host by lib/shaders/build.sh to
 * compile the offline .gsh files from the same text. */
#include <stdlib.h>
#include "gxcore/prelude.h"

/* The bit-field helpers decode bytes from UNORM texels by floor(t * 255 + 0.5), fields by floor(x / 2^n) and
 * mod(x, 2^m); exact while values stay below 2^24. CafeGLSL and Mesa's GL 4.3+ core both take "#version 430 core". */
#define PRELUDE_COMMON \
	"precision highp float;\n" \
	"vec4 gx_position(vec2 p, vec2 size) {\n" \
	"    vec2 n = p / size * 2.0 - 1.0;\n" \
	"    return vec4(n.x, n.y * GX_Y_SIGN, 0.0, 1.0);\n" \
	"}\n" \
	"float gx_byte(float t) { return floor(t * 255.0 + 0.5); }\n" \
	"float gx_bits(float x, float shift, float count) {\n" \
	"    return mod(floor(x / exp2(shift)), exp2(count));\n" \
	"}\n" \
	"float gx_bit(float x, float n) { return mod(floor(x / exp2(n)), 2.0); }\n"

/* gx_div(a, b): every division whose rounding could matter goes through it, so the GL twin can run it as Latte does
   (a multiply by a reciprocal); shaders must not depend on how it rounds */
#define DIV_EXACT "#define gx_div(a, b) ((a) / (b))\n"

/* GX2SetViewport maps NDC y = +1 to the first memory row of the viewport */
static const char prelude_gx2[] = "#version 430 core\n#define GX_GX2 1\n#define GX_Y_SIGN (-1.0)\n" PRELUDE_COMMON DIV_EXACT;
/* GL: window y = 0 (NDC y = -1) is FBO row 0, which is texture row 0 and glReadPixels row 0 */
static const char prelude_gl[] = "#version 430 core\n#define GX_GL 1\n#define GX_Y_SIGN (1.0)\n" PRELUDE_COMMON DIV_EXACT;
/* Latte-like divisions (GL test mode): a multiply by a reciprocal one ulp off (1 towards zero, 2 away from it; exact
   for powers of two), to expose every result that depends on the rounding of a division */
#define LATTE_PRELUDE(OP) "#version 430 core\n#define GX_GL 1\n#define GX_LATTE_DIV 1\n#define GX_Y_SIGN (1.0)\n" \
	PRELUDE_COMMON \
	"float gx_rcp(float b) {\n" \
	"    float r = 1.0 / b;\n" \
	"    return (floatBitsToUint(b) & 0x7FFFFFu) == 0u ? r : uintBitsToFloat(floatBitsToUint(r) " OP " 1u);\n" \
	"}\n" \
	"float gx_div(float a, float b) { return a * gx_rcp(b); }\n" \
	"vec2 gx_div(vec2 a, float b) { return a * gx_rcp(b); }\n" \
	"vec3 gx_div(vec3 a, float b) { return a * gx_rcp(b); }\n"
static const char prelude_latte_down[] = LATTE_PRELUDE("-");
static const char prelude_latte_up[] = LATTE_PRELUDE("+");

const char *gxc_prelude_text(enum gxc_prelude_kind kind, int latte_div)
{
	if (kind == GXC_PRELUDE_GX2)
		return prelude_gx2;
	return latte_div == 1 ? prelude_latte_down : latte_div == 2 ? prelude_latte_up : prelude_gl;
}

static int latte = -1;

void gxc_prelude_set_latte_div(int mode)
{
	latte = mode == 1 || mode == 2 ? mode : 0;
}

const char *gxc_prelude(void)
{
#ifdef GXC_BACKEND_GX2
	return prelude_gx2;
#else
	if (latte < 0) {
		const char *e = getenv("GXC_LATTE_DIV");
		latte = e && (*e == '1' || *e == '2') ? *e - '0' : 0;
	}
	return gxc_prelude_text(GXC_PRELUDE_GL, latte);
#endif
}
