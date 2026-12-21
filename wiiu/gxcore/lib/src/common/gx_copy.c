/* gxcore copy by draw (gx.h gxc_copy_rect), written on the public API so both back-ends run the same draw sequence
 * (Kronos gx_common.c). Cemu skips partial GX2CopySurfaceEx rectangles, and GX2CopySurface costs ~29 us of CPU a call
 * on the console (k9xfer): a draw is the portable copy. */
#include "gxcore/gx.h"
#include "internal.h"

void gxc_copy_rect(gxc_tex *dst, int dx, int dy, gxc_tex *src, int sx, int sy, int w, int h)
{
	gxc_prog *p = gxc_internal_copy_prog();
	float u[8], *v;
	if (!p || w <= 0 || h <= 0)
		return;
	gxc_set_target(dst);
	gxc_scissor(dx, dy, w, h);
	gxc_blend(GXC_BLEND_NONE);
	gxc_use(p);
	gxc_bind_tex(0, src);
	u[0] = (float)gxc_tex_width(dst);
	u[1] = (float)gxc_tex_height(dst);
	u[2] = u[3] = 0.0f;
	u[4] = (float)(sx - dx);
	u[5] = (float)(sy - dy);
	u[6] = u[7] = 0.0f;
	gxc_uniforms(u, sizeof(u));
	v = (float *)gxc_vtx_alloc(6 * 2 * sizeof(float));
	if (!v)
		return;
	v[0] = (float)dx;       v[1] = (float)dy;
	v[2] = (float)(dx + w); v[3] = (float)dy;
	v[4] = (float)(dx + w); v[5] = (float)(dy + h);
	v[6] = (float)dx;       v[7] = (float)dy;
	v[8] = (float)(dx + w); v[9] = (float)(dy + h);
	v[10] = (float)dx;      v[11] = (float)(dy + h);
	gxc_draw_triangles(v, 6);
	gxc_internal_count_copy();
}
