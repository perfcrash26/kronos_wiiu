/*  Wii U port of Kronos: the video core of the GX2 renderer, emulation side (core 1). KRONOS_GX2 (GX2=1).

    Everything the emulation can observe is vid_null.c's state machine, unchanged (design
    wiiu/DESIGN-WiiU.md): the VDP1 command walk, the erase cycle count, the frame swap with
    erase-on-swap, the VDP1 framebuffers as plain memory for the CPU, the clip and local-coordinate registers. On top
    of that each entry records what the renderer needs into the stream (vdp_rec.h), which the render thread
    (gxr_replay.c, core 0) consumes. Nothing here touches the GPU. GPL-2.0-or-later, as Kronos.
*/
#include <stdlib.h>
#include <string.h>

#include "ygl.h"
#include "vdp1.h"
#include "vdp2.h"
#include "vidcs.h"
#include "yabause.h"

#include "vdp_rec.h"
#include "gxr.h"
#include "krcensus.h"	/* the graphics census (bench census=1): counts only */

#define RING_BYTES (4u << 20)

Ygl *_Ygl;
int GlWidth = 320, GlHeight = 224;

static u32 *fb_mem[2];   /* the two VDP1 framebuffers, 512x256 32-bit as the GL path keeps them */
static int fb_made;      /* the GL path's _Ygl->vdp1_pbo[0] != 0: set at the first frame (setupFrame) or access */
static u32 fb_dirty[2][256 / 32];   /* rows written by the CPU since the last updateVdp1DrawingFBMem */
static int compose_pending;
static u32 vdp2_seq;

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
   if (_Ygl->vdp1fb_read_buf[frame] == NULL) {
      u32 f = (u32)frame;
      _Ygl->vdp1fb_read_buf[frame] = fb_mem[frame];
      /* a synchronous read-back is not done yet: for now a marker, so the stream shows how often games read */
      vrec_cost_enter();
      vrec_put(VREC_READBACK, 0, &f, 4);
      vrec_cost_leave();
   }
   return _Ygl->vdp1fb_read_buf[frame];
}

void syncVdp1FBBuffer(u32 addr)
{
   /* read and write buffers are the same memory here; note the row for the renderer (addr = pixel index) */
   u32 row = (addr >> 9) & 0xFF;
   fb_dirty[_Ygl->drawframe & 1][row >> 5] |= 1u << (row & 31);
}

/* the CPU-written rows of a frame go to the renderer (design 1.4: replayed as a draw of the flagged pixels) */
static void record_fb_rows(int frame)
{
   u32 *d = fb_dirty[frame & 1], *out, n = 0, r;
   for (r = 0; r < 256; r++)
      if (d[r >> 5] & (1u << (r & 31)))
         n++;
   if (!n)
      return;
   vrec_cost_enter();
   out = (u32 *)vrec_begin(VREC_VDP1_FB_CPU, 0, 8 + n * (4 + 512 * 4));
   if (out) {
      *out++ = (u32)frame;
      *out++ = n;
      for (r = 0; r < 256; r++)
         if (d[r >> 5] & (1u << (r & 31))) {
            *out++ = r;
            memcpy(out, fb_mem[frame] + r * 512, 512 * 4);
            out += 512;
         }
      vrec_commit();
      vrec_stats.fb_rows += n;
   }
   memset(d, 0, sizeof(fb_dirty[0]));
   vrec_cost_leave();
}

void updateVdp1DrawingFBMem(int frame)
{
   if (fb_made)
      record_fb_rows(frame);
   _Ygl->vdp1fb_write_buf[frame] = NULL;
}

void clearVDP1Framebuffer(int frame)
{
   _Ygl->vdp1fb_read_buf[frame] = NULL;   /* invalidateVDP1ReadFramebuffer */
   if (_Ygl->FBDirty[frame] != 0) {
      /* the CPU buffer is reset: rows written since the last sync are dropped, as the buffer's content is */
      memset(fb_dirty[frame & 1], 0, sizeof(fb_dirty[0]));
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
   u32 *out;
   _Ygl->colorRamIndex = line;
   _Ygl->ColorRamNeedSync = 1;
   vrec_cost_enter();
   out = (u32 *)vrec_begin(VREC_CRAM_VERSION, 0, 4 + 0x1000);
   if (out) {
      out[0] = (u32)line;
      memcpy(out + 1, Vdp2ColorRam, 0x1000);
      vrec_commit();
      vrec_stats.cram_versions++;
   }
   vrec_cost_leave();
}

/* first HBlank-in after VBlank-in (vdp2.c, the guard gains KRONOS_GX2): the frame's picture can be composed */
void waitVdp2DrawScreensEnd(int sync)
{
   struct vrec_compose c;
   (void)sync;
   if (!compose_pending)
      return;
   compose_pending = 0;
   c.frame = vrec_frame_tag;
   c.readframe = (u32)_Ygl->readframe;
   c.display_on = (Vdp2Regs->TVMD & 0x8000) ? 1 : 0;
   c.vdp2_seq = vdp2_seq;
   vrec_cost_enter();
   vrec_put(VREC_COMPOSE, 0, &c, sizeof(c));
   vrec_cost_leave();
}

/* the video interface */

static int gx2_init(void)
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
   if (!vrec_init(RING_BYTES) || !gxr_start())
      return -1;
   compose_pending = 0;
   return 0;
}

static void gx2_deinit(void)
{
   gxr_drain();
}

static void gx2_resize(int x, int y, unsigned int w, unsigned int h, int on) { (void)x; (void)y; (void)w; (void)h; (void)on; }
static void gx2_getscale(float *xr, float *yr, int *xu, int *yu) { *xr = 1.0f; *yr = 1.0f; *xu = 0; *yu = 0; }
static int gx2_isfullscreen(void) { return 0; }
static int gx2_vdp1reset(void) { return 0; }

static void gx2_vdp1draw(void)
{
   vrec_cost_enter();
   vrec_wrap_check();
   vrec_cost_leave();
   _Ygl->vpd1_running = 1;
   _Ygl->msb_shadow_count_[_Ygl->drawframe] = 0;
   Vdp1DrawCommands(Vdp1Ram, Vdp1Regs);
   _Ygl->vpd1_running = 0;
}

static void snap_regs(struct vrec_vdp1_regs *r, const Vdp1 *regs)
{
   r->sysclip_x1 = regs->systemclipX1;
   r->sysclip_y1 = regs->systemclipY1;
   r->sysclip_x2 = regs->systemclipX2;
   r->sysclip_y2 = regs->systemclipY2;
   r->userclip_x1 = regs->userclipX1;
   r->userclip_y1 = regs->userclipY1;
   r->userclip_x2 = regs->userclipX2;
   r->userclip_y2 = regs->userclipY2;
   r->local_x = regs->localX;
   r->local_y = regs->localY;
}

static void record_cmd(int kind, vdp1cmd_struct *cmd, Vdp1 *regs)
{
   struct vrec_vdp1_cmd_ev *e;
   if (krc_on) {
      uint32_t d1[4], d2[8];
      vrec_dirty_bits(d1, d2);
      krc_vdp1_cmd(kind, cmd, regs->systemclipX2, regs->systemclipY2, Vdp1Regs->TVMR & 1, d1, d2);
   }
   vrec_cost_enter();
   vrec_vdp1_flush_pages();
   e = (struct vrec_vdp1_cmd_ev *)vrec_begin(VREC_VDP1_CMD, (uint16_t)kind, sizeof(*e));
   if (e) {
      e->cmd = *cmd;
      snap_regs(&e->regs, regs);
      e->drawframe = (u32)_Ygl->drawframe;
      vrec_commit();
      vrec_stats.vdp1_cmds++;
   }
   vrec_cost_leave();
}

static void gx2_normal(vdp1cmd_struct *c, u8 *ram, Vdp1 *r) { (void)ram; record_cmd(VREC_K_NORMAL, c, r); }
static void gx2_scaled(vdp1cmd_struct *c, u8 *ram, Vdp1 *r) { (void)ram; record_cmd(VREC_K_SCALED, c, r); }
static void gx2_distorted(vdp1cmd_struct *c, u8 *ram, Vdp1 *r) { (void)ram; record_cmd(VREC_K_DISTORTED, c, r); }
static void gx2_polygon(vdp1cmd_struct *c, u8 *ram, Vdp1 *r) { (void)ram; record_cmd(VREC_K_POLYGON, c, r); }
static void gx2_polyline(vdp1cmd_struct *c, u8 *ram, Vdp1 *r) { (void)ram; record_cmd(VREC_K_POLYLINE, c, r); }
static void gx2_line(vdp1cmd_struct *c, u8 *ram, Vdp1 *r) { (void)ram; record_cmd(VREC_K_LINE, c, r); }

static void record_regs(enum vrec_type t, int kind, const Vdp1 *regs)
{
   struct vrec_vdp1_regs r;
   snap_regs(&r, regs);
   vrec_cost_enter();
   vrec_put(t, (uint16_t)kind, &r, sizeof(r));
   vrec_cost_leave();
   if (krc_on)
      krc_vdp1_state();
}

/* The VDP1 clipping and local-coordinate commands are emulation state kept by the renderer (VIDCSVdp1UserClipping,
   VIDCSVdp1SystemClipping, VIDCSVdp1LocalCoordinate in vidcs.c): the same register writes, without the drawing. */
static void gx2_userclip(vdp1cmd_struct *cmd, u8 *ram, Vdp1 *regs)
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
   record_regs(VREC_VDP1_CLIP, VREC_K_USERCLIP, regs);
}

static void gx2_systemclip(vdp1cmd_struct *cmd, u8 *ram, Vdp1 *regs)
{
   (void)ram;
   regs->systemclipX2 = cmd->CMDXC;
   regs->systemclipY2 = cmd->CMDYC;
   record_regs(VREC_VDP1_CLIP, VREC_K_SYSCLIP, regs);
}

static void gx2_localcoord(vdp1cmd_struct *cmd, u8 *ram, Vdp1 *regs)
{
   (void)ram;
   regs->localX = cmd->CMDXA;
   regs->localY = cmd->CMDYA;
   record_regs(VREC_VDP1_LOCAL, VREC_K_LOCAL, regs);
}

static int gx2_erasewrite(int id)
{
   int shift, limits[4], cycles;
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
   cycles = ((limits[2] - limits[0]) * (limits[3] - limits[1])) >> (Vdp1Regs->TVMR & 0x1);
   {
      struct vrec_vdp1_erase e;
      e.frame = (u32)id;
      e.ewdr = Vdp1Regs->EWDR;
      e.ewlr = Vdp1Regs->EWLR;
      e.ewrr = Vdp1Regs->EWRR;
      e.tvmr = Vdp1Regs->TVMR;
      e.cycles = (u32)cycles;
      if (krc_on)
         krc_vdp1_erase();
      vrec_cost_enter();
      vrec_put(VREC_VDP1_ERASE, 0, &e, sizeof(e));
      vrec_cost_leave();
   }
   return cycles;
}

static void gx2_framechange(void)
{
   u32 current_drawframe, sw[2];
   if (_Ygl->shallVdp1Erase[_Ygl->readframe] != 0) {
      _Ygl->shallVdp1Erase[_Ygl->readframe] = 0;
      gx2_erasewrite(_Ygl->readframe);
      clearVDP1Framebuffer(_Ygl->readframe);
   }
   current_drawframe = _Ygl->drawframe;
   _Ygl->drawframe = _Ygl->readframe;
   _Ygl->readframe = current_drawframe;
   _Ygl->vdp1fb_read_buf[_Ygl->drawframe] = NULL;
   sw[0] = (u32)_Ygl->drawframe;
   sw[1] = (u32)_Ygl->readframe;
   vrec_cost_enter();
   vrec_put(VREC_VDP1_SWAP, 0, sw, sizeof(sw));
   vrec_cost_leave();
   if (krc_on)
      krc_vdp1_swap();
}

static void record_list(enum vrec_type t)
{
   struct vrec_vdp1_list l;
   l.drawframe = (u32)_Ygl->drawframe;
   l.readframe = (u32)_Ygl->readframe;
   l.tvmr = Vdp1Regs->TVMR;
   l.fbcr = Vdp1Regs->FBCR;
   l.ptmr = Vdp1Regs->PTMR;
   if (krc_on) {
      uint32_t d1[4], d2[8];
      vrec_dirty_bits(d1, d2);
      if (t == VREC_VDP1_LIST_BEGIN)
         krc_list_begin(l.tvmr, l.fbcr, d1);
      else
         krc_list_end();
   }
   vrec_cost_enter();
   if (t == VREC_VDP1_LIST_BEGIN)
      vrec_vdp1_flush_pages();
   vrec_put(t, 0, &l, sizeof(l));
   vrec_cost_leave();
}

static void gx2_start_render(void) { record_list(VREC_VDP1_LIST_BEGIN); }
static void gx2_end_render(void) { record_list(VREC_VDP1_LIST_END); }

static int gx2_vdp2reset(void) { return 0; }

/* VBlank-in: the frame's VDP2 state (dirty VRAM pages, per-line registers, colour-RAM line map); the vertical cell
   scroll table is not captured: vdp2_nbg reads it from the VRAM copy */
static void gx2_vdp2draw(void)
{
   struct vrec_vdp2_frame *f;
   u32 lines = (u32)yabsys.VBlankLineCount, i, size;
   u8 *p;
   if (lines > 270)
      lines = 270;
   vrec_cost_enter();
   vrec_wrap_check();
   vrec_vdp2_flush_pages();
   /* colour RAM as it is now, as version 511 (gxr_int.h GXR_CRAM_LIVE): Kronos-GL's draw at this point reads it
      directly (line colour screen, special colour calculation by colour MSB) */
   {
      u32 *out = (u32 *)vrec_begin(VREC_CRAM_VERSION, 0, 4 + 0x1000);
      if (out) {
         out[0] = 511;
         memcpy(out + 1, Vdp2ColorRam, 0x1000);
         vrec_commit();
      }
   }
   size = sizeof(*f) + lines * sizeof(Vdp2) + lines * 4;
   f = (struct vrec_vdp2_frame *)vrec_begin(VREC_VDP2_FRAME, 0, size);
   if (f) {
      f->lines = lines;
      f->flags = (Vdp2Regs->TVMD & 0x8000) ? VREC_F2_DISPLAY_ON : 0;
      f->vdp2_size = sizeof(Vdp2);
      f->is_pal = (u32)yabsys.IsPal;
      p = (u8 *)(f + 1);
      memcpy(p, Vdp2Lines, lines * sizeof(Vdp2));
      p += lines * sizeof(Vdp2);
      for (i = 0; i < lines; i++)
         ((int32_t *)p)[i] = _Ygl->colorRamIndexFull[i];
      vrec_commit();
      vdp2_seq++;
   }
   vrec_cost_leave();
   if (krc_on)
      krc_vdp2_frame(Vdp2Lines, lines, Vdp2Regs->TVMD);
   compose_pending = 1;
}

static void gx2_getglsize(int *w, int *h) { *w = GlWidth; *h = GlHeight; }
static void gx2_setsetting(int type, int value) { (void)type; (void)value; }
static void gx2_sync(void) {}
static void gx2_dispoff(void) {}
static void gx2_compose(Vdp2 *regs) { (void)regs; }
static void gx2_void(void) {}
/* VIDCSGenFrameBuffer builds the VDP1 buffers at the start of the first frame (YglGenerate), from which on the
   erase is charged its cycles; do the same, or early erases cost nothing and VDP1 timing drifts */
static int gx2_setupframe(void) { make_fb(); return 0; }
static pixel_t *gx2_extract(u32 screen, int *w, int *h) { (void)screen; *w = 0; *h = 0; return NULL; }
static void gx2_vdp1scale(int scale) { (void)scale; }

VideoInterface_struct VIDCS = {
   VIDCORE_CS,
   "GX2 renderer (Wii U port)",
   gx2_init,
   gx2_deinit,
   gx2_resize,
   gx2_getscale,
   gx2_isfullscreen,
   gx2_vdp1reset,
   gx2_vdp1draw,
   gx2_normal, gx2_scaled, gx2_distorted, gx2_polygon, gx2_polyline, gx2_line,
   gx2_userclip, gx2_systemclip, gx2_localcoord,
   gx2_erasewrite,
   gx2_framechange,
   NULL,
   gx2_vdp2reset,
   gx2_vdp2draw,
   gx2_getglsize,
   gx2_setsetting,
   gx2_sync,
   gx2_dispoff,
   gx2_compose,
   gx2_void,           /* composeVDP1 */
   gx2_setupframe,
   gx2_void,           /* FinsihDraw */
   gx2_void,           /* Vdp1FBDraw */
   gx2_extract,
   gx2_vdp1scale,
   gx2_start_render,
   gx2_end_render,
};
