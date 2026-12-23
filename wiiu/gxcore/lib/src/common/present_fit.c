/* gxcore present fit (gx.h gxc_present_fit): the picture rectangle on a screen, shared by the GX2 present and tests. */
#include "gxcore/gx.h"

void gxc_present_fit(unsigned scr_w, unsigned scr_h, unsigned pic_w, unsigned pic_h, enum gxc_present_scale s,
		     struct gxc_present_rect *r)
{
	float W = (float)scr_w, H = (float)scr_h, sw = (float)pic_w, sh = (float)pic_h, w = W, h = W * sh / sw;
	if (h > H) {
		h = H;
		w = H * sw / sh;
	}
	if (s == GXC_PRESENT_INTEGER) {	/* the largest whole multiple that fits */
		float k = (float)(int)(w / sw);
		if (k >= 1.0f) {
			w = k * sw;
			h = k * sh;
		}
	}
	r->x = (float)(int)((W - w) / 2);
	r->y = (float)(int)((H - h) / 2);
	r->w = w;
	r->h = h;
}
