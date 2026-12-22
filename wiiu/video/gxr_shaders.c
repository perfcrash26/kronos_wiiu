/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_shaders: the program table (gxr_shaders.h). */
#include <stddef.h>
#include "gxcore/gx.h"
#include "gxr_shaders.h"
#include "gxr_vdp1_shaders.h"
#include "gxr_vdp2_shaders.h"

static const char *const s_draw[] = { "u_ram", "u_dst", NULL };
static const char *const s_nbg[] = { "u_vram", "u_cram", NULL };
static const char *const s_spr[] = { "u_fb", "u_ctab", "u_cram", NULL };
static const char *const s_sel[] = { "u_l0", "u_l1", "u_l2", "u_l3", "u_ctab", "u_spa", "u_l4", NULL };
static const char *const s_blend[] = { "u_atl", "u_ctab", "u_sel", NULL };
static const char *const s_cfill[] = { "u_ctab", NULL };

const struct gxr_shader_src gxr_shader_src[GXR_P_N] = {
	[GXR_P_VDP1_DRAW] = { "vdp1_draw", vs_draw, fs_draw, GXC_VL_P2T2C4, s_draw },
	[GXR_P_VDP1_FILL] = { "vdp1_fill", vs_fill, fs_fill, GXC_VL_P2, NULL },
	[GXR_P_VDP2_UPLOAD] = { "vdp2_upload", vs_upload, fs_upload, GXC_VL_P2, NULL },
	[GXR_P_VDP2_NBG] = { "vdp2_nbg", vs_nbg, fs_nbg, GXC_VL_P2, s_nbg },
	[GXR_P_VDP2_RBG] = { "vdp2_rbg", vs_rbg, fs_rbg, GXC_VL_P2, s_nbg },
	[GXR_P_CMP_SPR] = { "cmp_spr", vs_compose, fs_cmp_spr, GXC_VL_P2, s_spr },
	[GXR_P_CMP_SEL] = { "cmp_sel", vs_compose, fs_cmp_sel, GXC_VL_P2, s_sel },
	[GXR_P_CMP_BLEND] = { "cmp_blend", vs_compose, fs_cmp_blend_real, GXC_VL_P2, s_blend },
	[GXR_P_CMP_BLEND_KM] = { "cmp_blend_km", vs_compose, fs_cmp_blend_model, GXC_VL_P2, s_blend },
	[GXR_P_CMP_FILL] = { "cmp_fill", vs_cfill, fs_cfill, GXC_VL_P2, s_cfill },
};

static uint64_t fnv(uint64_t h, const char *s)
{
	while (*s) {
		h ^= (unsigned char)*s++;
		h *= 0x100000001b3ull;
	}
	return h;
}

uint64_t gxr_shader_hash(const char *prelude, const char *vs, const char *fs)
{
	uint64_t h = 0xcbf29ce484222325ull;
	h = fnv(h, prelude);
	h = fnv(h, vs);
	h = fnv(h, "\n--\n");
	return fnv(h, fs);
}
