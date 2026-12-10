/*  Wii U port of Kronos: the video side for builds without a renderer (KRONOS_NULLVID).

    The emulation core reaches into the renderer in two ways: the video interface (here a VIDCS with nothing
    drawn, so libretro.c's core list is unchanged) and, from vdp1.c, vdp2.c, peripheral.c and libretro.c, the
    renderer state _Ygl and its VDP1 framebuffer helpers. This file supplies both and keeps everything the
    emulation can observe the same as with the compute renderer (core/video/opengl/compute_shader):
      - the VDP1 draw call walks the command list (Vdp1DrawCommands), which is emulation, not drawing;
      - the erase returns the same cycle count from the same EWLR/EWRR arithmetic, and 0 before the framebuffer
        exists, as VIDCSEraseWriteVdp1;
      - the draw/read frame swap, erase-on-swap and FBDirty clearing of VIDCSFrameChangeVdp1/clearVDP1Framebuffer;
      - the VDP1 framebuffers as plain memory, so CPU reads see CPU writes (nothing else draws into them).
    The GX2 renderer replaces this file. GPL-2.0-or-later, as Kronos.
*/
#include <stdlib.h>
#include <string.h>

#include "ygl.h"
#include "vdp1.h"
#include "vdp2.h"
#include "vidcs.h"
#include "yabause.h"

Ygl *_Ygl;
int GlWidth = 320, GlHeight = 224;

static u32 *fb_mem[2];   /* the two VDP1 framebuffers, 512x256 32-bit as the GL path keeps them */
static int fb_made;      /* the GL path's _Ygl->vdp1_pbo[0] != 0: set at the first frame (setupFrame) or access */

static void make_fb(void)
{
   int i;
   if (fb_made)
      return;
   for (i = 0; i < 2; i++)
      if (!fb_mem[i])
         fb_mem[i] = (u32 *)calloc(512 * 256, 4);
   fb_made = 1;
}

/* framebuffer helpers used by vdp1.c (commongl.c in the GL build) */

u32 *getVDP1WriteFramebuffer(int frame)
{
   make_fb();
   _Ygl->vdp1fb_write_buf[frame] = fb_mem[frame];
   return fb_mem[frame];
}

u32 *getVDP1ReadFramebuffer(void)
{
   int frame = _Ygl->drawframe;
   make_fb();
   if (_Ygl->vdp1fb_read_buf[frame] == NULL)
      _Ygl->vdp1fb_read_buf[frame] = fb_mem[frame];
   return _Ygl->vdp1fb_read_buf[frame];
}

void syncVdp1FBBuffer(u32 addr)
{
   (void)addr;   /* read and write buffers are the same memory here */
}

void updateVdp1DrawingFBMem(int frame)
{
   _Ygl->vdp1fb_write_buf[frame] = NULL;
}

void clearVDP1Framebuffer(int frame)
{
   _Ygl->vdp1fb_read_buf[frame] = NULL;   /* invalidateVDP1ReadFramebuffer */
   if (_Ygl->FBDirty[frame] != 0) {
      memset(getVDP1WriteFramebuffer(frame), 0, 512 * 256 * 4);
      updateVdp1DrawingFBMem(frame);
      _Ygl->FBDirty[frame] = 0;
   }
}

void YglGenerate(void)
{
   make_fb();
}

void syncVDP2ColorLine(int line)
{
   _Ygl->colorRamIndex = line;
   _Ygl->ColorRamNeedSync = 1;
}

void waitVdp2DrawScreensEnd(int sync)
{
   (void)sync;
}

/* the video interface */

static int null_init(void)
{
   if (_Ygl == NULL)
      _Ygl = (Ygl *)calloc(1, sizeof(Ygl));
   if (_Ygl == NULL)
      return -1;
   _Ygl->width = 320;
   _Ygl->height = 224;
   _Ygl->rwidth = 320;
   _Ygl->rheight = 224;
   _Ygl->drawframe = 0;
   _Ygl->readframe = 1;
   _Ygl->vdp1ratio = 1.0;
   return 0;
}

static void null_deinit(void) {}
static void null_resize(int x, int y, unsigned int w, unsigned int h, int on) { (void)x; (void)y; (void)w; (void)h; (void)on; }
static void null_getscale(float *xr, float *yr, int *xu, int *yu) { *xr = 1.0f; *yr = 1.0f; *xu = 0; *yu = 0; }
static int null_isfullscreen(void) { return 0; }
static int null_vdp1reset(void) { return 0; }

static void null_vdp1draw(void)
{
   _Ygl->vpd1_running = 1;
   _Ygl->msb_shadow_count_[_Ygl->drawframe] = 0;
   Vdp1DrawCommands(Vdp1Ram, Vdp1Regs);
   _Ygl->vpd1_running = 0;
}

static void null_cmd(vdp1cmd_struct *cmd, u8 *ram, Vdp1 *regs) { (void)cmd; (void)ram; (void)regs; }

/* The VDP1 clipping and local-coordinate commands are emulation state kept by the renderer (VIDCSVdp1UserClipping,
   VIDCSVdp1SystemClipping, VIDCSVdp1LocalCoordinate in vidcs.c): the same register writes, without the drawing. */
static void null_userclip(vdp1cmd_struct *cmd, u8 *ram, Vdp1 *regs)
{
   (void)ram;
   if ((cmd->CMDXC > regs->systemclipX2) && (cmd->CMDYC > regs->systemclipY2)) {
      regs->localX = 0;
      regs->localY = 0;
   }
   regs->userclipX1 = cmd->CMDXA;
   regs->userclipY1 = cmd->CMDYA;
   regs->userclipX2 = cmd->CMDXC;
   regs->userclipY2 = cmd->CMDYC;
}

static void null_systemclip(vdp1cmd_struct *cmd, u8 *ram, Vdp1 *regs)
{
   (void)ram;
   regs->systemclipX2 = cmd->CMDXC;
   regs->systemclipY2 = cmd->CMDYC;
}

static void null_localcoord(vdp1cmd_struct *cmd, u8 *ram, Vdp1 *regs)
{
   (void)ram;
   regs->localX = cmd->CMDXA;
   regs->localY = cmd->CMDYA;
}

static int null_erasewrite(int id)
{
   int shift, limits[4];
   (void)id;
   if (!fb_made)
      return 0;
   _Ygl->vdp1_stencil_mode = 0;
   shift = ((Vdp1Regs->TVMR & 0x1) == 1) ? 4 : 3;
   limits[0] = ((Vdp1Regs->EWLR >> 9) & 0x3F) << shift;
   limits[1] = ((Vdp1Regs->EWLR) & 0x1FF);
   limits[2] = (((Vdp1Regs->EWRR >> 9) & 0x7F) << shift) - 1;
   limits[3] = ((Vdp1Regs->EWRR) & 0x1FF);
   if ((limits[2] == -1) || (limits[3] == 0))
      return 0;
   if ((limits[0] >= limits[2]) || (limits[1] > limits[3]))
      return 0;
   return ((limits[2] - limits[0]) * (limits[3] - limits[1])) >> (Vdp1Regs->TVMR & 0x1);
}

static void null_framechange(void)
{
   u32 current_drawframe;
   if (_Ygl->shallVdp1Erase[_Ygl->readframe] != 0) {
      _Ygl->shallVdp1Erase[_Ygl->readframe] = 0;
      null_erasewrite(_Ygl->readframe);
      clearVDP1Framebuffer(_Ygl->readframe);
   }
   current_drawframe = _Ygl->drawframe;
   _Ygl->drawframe = _Ygl->readframe;
   _Ygl->readframe = current_drawframe;
   _Ygl->vdp1fb_read_buf[_Ygl->drawframe] = NULL;
}

static int null_vdp2reset(void) { return 0; }
static void null_vdp2draw(void) {}
static void null_getglsize(int *w, int *h) { *w = GlWidth; *h = GlHeight; }
static void null_setsetting(int type, int value) { (void)type; (void)value; }
static void null_sync(void) {}
static void null_dispoff(void) {}
static void null_compose(Vdp2 *regs) { (void)regs; }
static void null_void(void) {}
/* VIDCSGenFrameBuffer builds the VDP1 buffers at the start of the first frame (YglGenerate), from which on the
   erase is charged its cycles; do the same, or early erases cost nothing and VDP1 timing drifts */
static int null_setupframe(void) { make_fb(); return 0; }
static pixel_t *null_extract(u32 screen, int *w, int *h) { (void)screen; *w = 0; *h = 0; return NULL; }
static void null_vdp1scale(int scale) { (void)scale; }

VideoInterface_struct VIDCS = {
   VIDCORE_CS,
   "No video (Wii U port, emulation only)",
   null_init,
   null_deinit,
   null_resize,
   null_getscale,
   null_isfullscreen,
   null_vdp1reset,
   null_vdp1draw,
   null_cmd, null_cmd, null_cmd, null_cmd, null_cmd, null_cmd,   /* normal, scaled, distorted, polygon, polyline, line */
   null_userclip, null_systemclip, null_localcoord,
   null_erasewrite,
   null_framechange,
   NULL,
   null_vdp2reset,
   null_vdp2draw,
   null_getglsize,
   null_setsetting,
   null_sync,
   null_dispoff,
   null_compose,
   null_void,          /* composeVDP1 */
   null_setupframe,
   null_void,          /* FinsihDraw */
   null_void,          /* Vdp1FBDraw */
   null_extract,
   null_vdp1scale,
   null_void,          /* startVdp1Render */
   null_void,          /* endVdp1Render */
};
