/* gxcore GL back-end: an EGL surfaceless context for the calling thread (device.h gxc_gl_context_surfaceless), as the
 * x86 twins of Kronos and gxlab's tests made their own. */
#include <stddef.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include "gxcore/device.h"

int gxc_gl_context_surfaceless(void)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	static const EGLint cattr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
	static const EGLint xattr[] = { EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK,
					EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
	EGLDisplay dpy = gpd ? gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
	EGLint maj, min, n;
	EGLConfig cfg;
	EGLContext ctx;
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &maj, &min) || !eglBindAPI(EGL_OPENGL_API) ||
	    !eglChooseConfig(dpy, cattr, &cfg, 1, &n) || n < 1)
		return 0;
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xattr);
	return ctx != EGL_NO_CONTEXT && eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
}
