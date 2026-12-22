/*  Wii U port of Kronos: SH2WriteNotify of the SH-2 block cache core (krblk_int.h) and its filter (krblk.h
    krblk_notify_needed, kr_wn_filter): a write discards the blocks over the entries it turns back to decode.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "yabause.h"
#include "krblk.h"
#include "krppc.h"
#include "krledger.h"
#include "krprobe.h"
#include "krhot.h"
#include "krwhy.h"
#include "krblk_int.h"   /* last: its short names are macros */

/* SH2WriteNotify calls this for each CPU in turn. The interpreter's version notifies both CPUs from each
   call and the address twice (two mirrors that index the same entry); the entries it leaves are these. */
static void krblk_write_notify_body(SH2_struct *context, u32 start, u32 length);
void krblk_write_notify(SH2_struct *context, u32 start, u32 length)
{
   static u32 n;
   if (UNLIKELY(krl_on) && (n++ & 15) == 0)   /* ledger: one call in 16 timed, scaled */
   {
      const uint64_t t0 = krl_now();
      krblk_write_notify_body(context, start, length);
      krl_acc[KRL_NOTIFY] += (krl_now() - t0) * 16;
      return;
   }
   krblk_write_notify_body(context, start, length);
}

int kr_wn_filter = 1;

/* write-notify filter (krblk.h): would the notify of [start, start + length) change either CPU's table? It visits the
   halfwords start, start + 2, ... below start + length, as the body does: per 256-byte page of Work RAM one tag
   test, elsewhere (BIOS, other fetch areas, the cache data array) the entries themselves. */
static INLINE int entry_live(int id, u32 a)
{
   const u32 idx = (a >> 1) & krblk_interp.mask[id];
   const opcode_func e0 = krblk_interp.code[0][id][idx], e1 = krblk_interp.code[1][id][idx];
   return (e0 != krblk_interp.out_of_int && e0 != krblk_interp.decode) ||
          (e1 != krblk_interp.out_of_int && e1 != krblk_interp.decode);
}

int krblk_notify_needed(u32 start, u32 length)
{
   const int top = start >> 29;
   u32 a, end;

   if (top == 0x0 || top == 0x1)
      start &= 0x1FFFFFFF;
   else if (top != 0x6)
      return 0;
   end = start + length;
   for (a = start; a < end;)
   {
      const int id = krblk_interp.id[(a >> 20) & 0xFFF];
      const u32 pend = (a | 0xFF) + 1;
      if (id == 1 || id == 6)
      {
         const u8 tag = krblk_codepg[id == 1 ? 0 : 1][(a >> 8) & 0xFFF];
         if (tag & KRBLK_PG_CODE)
            return 1;
         /* (a watched-page hook would go here, on the KRBLK_PG_WATCH_* bits of tag) */
         a += ((pend - a + 1) >> 1) << 1;   /* the first visited halfword on the next page */
      }
      else
      {
         const u32 stop = pend < end ? pend : end;
         for (; a < stop; a += 2)
            if (entry_live(id, a))
               return 1;
      }
   }
   return 0;
}

static void krblk_write_notify_body(SH2_struct *context, u32 start, u32 length)
{
   const int cpu = context->isslave;
   const int top = start >> 29;
   u32 i;

   if (krl_on)
   {
      KRL_TALLY(KRL_C_NOTIFY_CALLS, 1);
      KRL_TALLY(KRL_C_NOTIFY_HALFWORDS, (length + 1) / 2);
   }
   if (top == 0x0 || top == 0x1)
      start &= 0x1FFFFFFF;
   else if (top != 0x6)
      return;
   for (i = 0; i < length; i += 2)
   {
      const u32 a = start + i;
      const int id = krblk_interp.id[(a >> 20) & 0xFFF];
      const u32 idx = (a >> 1) & krblk_interp.mask[id];
      opcode_func *e = &krblk_interp.code[cpu][id][idx];
      if (*e != krblk_interp.out_of_int && *e != krblk_interp.decode)
      {
         *e = krblk_interp.decode;
#if KR_MEASURE
         if (UNLIKELY(krwhy_on))
         {
            why_in_notify = 1;
            why_w.addr = a;
            why_w.len = length;
            why_w.src = krwhy_src;
            why_w.wpc = krwhy_wpc;
         }
#endif
         krblk_touch(cpu, id, idx);
#if KR_MEASURE
         why_in_notify = 0;
#endif
         if (krl_on)
            KRL_TALLY(KRL_C_NOTIFY_HITS, 1);
      }
   }
}
