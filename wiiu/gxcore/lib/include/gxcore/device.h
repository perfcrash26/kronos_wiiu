/* gxcore device: GPU bring-up and ProcUI-safe shutdown (I2).
 *
 * Contract:
 * - gxc_device_init runs on the thread that will own the GPU (GX2 belongs to the core that called GX2Init; every
 *   gxcore GPU call after it comes from that thread). With GXC_DEVICE_OWN_WHB it calls WHBGfxInit itself (an owner
 *   thread on core 0, as Kronos); without it the app already did (gxlab, PPSSPP's frontend).
 * - init makes gxcore's own GX2 context state, binds it and sets the default state: depth off, cull off, alpha test
 *   off, colour writes RGBA, logic op copy, blend off, uniform-block shader mode (GXC_DEVICE_GX2_DEFAULTS: not set; the
 *   portable layer sets its shader mode per program, gxlab's own tests the rest).
 * - gxc_device_bind_context: back to gxcore's context after anything that changes the GPU state behind it (GX2Clear*,
 *   a WHBGfx frame, another library). Cheap.
 * - leaving: gxc_device_quiesce while the app still owns the foreground (the GPU finishes); gxc_device_shutdown after
 *   ProcUI released it: WHBGfxShutdown only if init called WHBGfxInit, no GPU wait, nothing freed (an early Kronos
 *   build hung freeing after EXITING). owner.h calls both in that order.
 * - GL back-end: a current GL 4.3+ core context must exist on the calling thread (tests: EGL surfaceless). */
#ifndef GXCORE_DEVICE_H
#define GXCORE_DEVICE_H
#ifdef __cplusplus
extern "C" {
#endif

#define GXC_DEVICE_OWN_WHB 1u
#define GXC_DEVICE_GX2_DEFAULTS 2u	/* leave the new context as GX2 sets it up (no default state: callers set their own) */

int gxc_device_init(unsigned flags);		/* 1 = ready */
int gxc_device_ready(void);
void gxc_device_bind_context(void);
void gxc_device_default_state(void);
void gxc_device_quiesce(void);
void gxc_device_shutdown(void);
const char *gxc_backend_name(void);		/* "gx2" / "gl" */
/* GL back-end: an EGL surfaceless (Mesa) desktop GL 4.3+ core context made current on the calling thread, before
 * gxc_device_init (tests, emulator x86 twins). 1 = current. Other back-ends: 1, nothing done. */
int gxc_gl_context_surfaceless(void);

#ifdef __cplusplus
}
#endif
#endif
