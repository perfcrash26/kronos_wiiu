/* gxcore device on GX2 (device.h), from Kronos gx_gx2.c (init, default state, ProcUI-safe shutdown). */
#include <string.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/context.h>
#include <gx2/event.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <whb/gfx.h>
#include "gxcore/device.h"
#include "gxcore/gx2.h"
#include "gxcore/log.h"

static GX2ContextState *ctx;
static GX2Sampler samplers[2];
static int up, own_whb;

const char *gxc_backend_name(void)
{
	return "gx2";
}

int gxc_gl_context_surfaceless(void)
{
	return 1;	/* GL back-end only */
}

void gxc_device_default_state(void)
{
	GX2SetDepthOnlyControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS);
	GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, FALSE, FALSE);
	GX2SetAlphaTest(FALSE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
	GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
	GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, 0, 0, 0, 0, 0, 0, 0);
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
}

int gxc_device_init(unsigned flags)
{
	if (up)
		return 1;
	if (flags & GXC_DEVICE_OWN_WHB) {
		if (!WHBGfxInit()) {
			gxc_log("gxc device: WHBGfxInit failed");
			return 0;
		}
		own_whb = 1;
	}
	ctx = (GX2ContextState *)MEMAllocFromDefaultHeapEx(sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
	if (!ctx)
		return 0;
	memset(ctx, 0, sizeof(*ctx));
	GX2SetupContextStateEx(ctx, TRUE);
	GX2SetContextState(ctx);
	if (!(flags & GXC_DEVICE_GX2_DEFAULTS))
		gxc_device_default_state();
	GX2InitSampler(&samplers[GXC_SAMPLER_NEAREST], GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_POINT);
	GX2InitSampler(&samplers[GXC_SAMPLER_LINEAR], GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);
	up = 1;
	gxc_log("gxc device: GX2 up (%s WHBGfx)", own_whb ? "own" : "app's");
	return 1;
}

int gxc_device_ready(void)
{
	return up;
}

void gxc_device_bind_context(void)
{
	if (ctx)
		GX2SetContextState(ctx);
}

GX2ContextState *gxc_gx2_context(void)
{
	return ctx;
}

GX2Sampler *gxc_gx2_sampler(int kind)
{
	return &samplers[kind == GXC_SAMPLER_LINEAR];
}

/* while the app still owns the foreground: the GPU finishes */
void gxc_device_quiesce(void)
{
	if (up)
		GX2DrawDone();
}

/* after ProcUI released the foreground: WHBGfxShutdown only (an early Kronos build hung on GX2DrawDone, program frees
   and DestroyGLSLCompiler here; the Yabause player's order exits cleanly on the console). Buffers go with the process. */
void gxc_device_shutdown(void)
{
	if (!up)
		return;
	up = 0;
	if (own_whb)
		WHBGfxShutdown();
}
