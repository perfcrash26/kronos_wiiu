/* gxcore internals shared by the back-ends (not installed). */
#ifndef GXCORE_INTERNAL_H
#define GXCORE_INTERNAL_H
#include <stdint.h>

/* the library's own programs: GLSL bodies (lib/shaders, generated into shaders_text.c) and, on GX2, their offline
 * .gsh (lib/src/gx2/gsh/) */
extern const char gxc_shader_copy_vs[], gxc_shader_copy_fs[], gxc_shader_present_vs[], gxc_shader_present_fs[];
#ifdef GXC_BACKEND_GX2
extern const uint8_t gxc_copy_gsh[], gxc_present_gsh[];
#endif
void gxc_internal_count_copy(void);

#ifdef GXC_BACKEND_GX2
#include "gxcore/gx.h"
/* gx.c <-> present.c: the caller's target, viewport and scissor (restored after a present, program unbound); the
 * stats; present's own teardown */
typedef struct gxc_internal_target { gxc_tex *target; int vp[4], sc[4]; } gxc_internal_target;
void gxc_internal_target_save(gxc_internal_target *s);
void gxc_internal_target_restore(const gxc_internal_target *s);
gxc_gx_stats *gxc_internal_stats(void);
void gxc_internal_present_shutdown(void);
#endif

#endif
