/* gxcore GX2 fences (stream.h): GPU timestamps of submitted command buffers. */
#include <coreinit/time.h>
#include <gx2/event.h>
#include <gx2/state.h>
#include "gxcore/stream.h"

gxc_fence gxc_fence_submit(void)
{
	GX2Flush();
	return (gxc_fence)GX2GetLastSubmittedTimeStamp();
}

int gxc_fence_done(gxc_fence f)
{
	return !f || (gxc_fence)GX2GetRetiredTimeStamp() >= f;
}

void gxc_fence_wait(gxc_fence f)
{
	if (f)
		GX2WaitTimeStamp((OSTime)f);
}

static gxc_fence op_submit(void *c) { (void)c; return gxc_fence_submit(); }
static int op_done(void *c, gxc_fence f) { (void)c; return gxc_fence_done(f); }
static void op_wait(void *c, gxc_fence f) { (void)c; gxc_fence_wait(f); }
static const gxc_fence_ops gx2_fences = { op_submit, op_done, op_wait, NULL };

const gxc_fence_ops *gxc_fence_default_ops(void)
{
	return &gx2_fences;
}
