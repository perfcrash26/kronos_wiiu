/* gxcore vertex layouts (gx.h): built-ins + guest-registered ones. Shared by both back-ends. */
#include <string.h>
#include "gxcore/gx.h"

static const gxc_attr l_p2[] = { { "a_pos", 2, GXC_ATTR_F32, 0 } };
static const gxc_attr l_p2t2[] = { { "a_pos", 2, GXC_ATTR_F32, 0 }, { "a_uv", 2, GXC_ATTR_F32, 8 } };
static const gxc_attr l_p2t2c4[] = { { "a_pos", 2, GXC_ATTR_F32, 0 }, { "a_uv", 2, GXC_ATTR_F32, 8 }, { "a_col", 4, GXC_ATTR_F32, 16 } };
static const gxc_attr l_p4[] = { { "a_pos", 4, GXC_ATTR_F32, 0 } };

static struct {
	gxc_attr a[GXC_MAX_ATTRS];
	unsigned n, stride;
} layouts[GXC_MAX_LAYOUTS];
static int count;

static void builtins(void)
{
	if (count)
		return;
	memcpy(layouts[0].a, l_p2, sizeof(l_p2)); layouts[0].n = 1; layouts[0].stride = 8;
	memcpy(layouts[1].a, l_p2t2, sizeof(l_p2t2)); layouts[1].n = 2; layouts[1].stride = 16;
	memcpy(layouts[2].a, l_p2t2c4, sizeof(l_p2t2c4)); layouts[2].n = 3; layouts[2].stride = 32;
	memcpy(layouts[3].a, l_p4, sizeof(l_p4)); layouts[3].n = 1; layouts[3].stride = 16;
	count = GXC_VL_BUILTIN;
}

int gxc_layout_register(const gxc_attr *attrs, unsigned n, unsigned stride)
{
	builtins();
	if (count >= GXC_MAX_LAYOUTS || n > GXC_MAX_ATTRS)
		return -1;
	memcpy(layouts[count].a, attrs, n * sizeof(*attrs));
	layouts[count].n = n;
	layouts[count].stride = stride;
	return count++;
}

unsigned gxc_layout_stride(int l)
{
	builtins();
	return l >= 0 && l < count ? layouts[l].stride : 0;
}

unsigned gxc_layout_attrs(int l, const gxc_attr **out)
{
	builtins();
	if (l < 0 || l >= count) {
		*out = NULL;
		return 0;
	}
	*out = layouts[l].a;
	return layouts[l].n;
}
