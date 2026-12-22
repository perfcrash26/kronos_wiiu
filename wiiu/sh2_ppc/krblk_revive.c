/*  Wii U port of Kronos: F5 of the SH-2 block cache, a discarded compiled block taken back as it was (krblk.h
    krblk_revive, krblk_int.h). Owns the switch, its counters and the per-CPU hints of the last discarded block by PC.
    Entry points: note (a discard), forget (the code area emptied), revive (from the pool's build).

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

/* F5 (krblk.h krblk_revive): per CPU, by PC, the pool index of the last compiled block discarded there (0: none). Only a
   hint: blk_revive checks the slot itself. Emptied by a flush. */
int krblk_revive = 1;   /* krblk.h; on by default (measured on the console: 1.0-1.4 ms a frame saved, a revive costs ~0) */
u32 krblk_revived[2], krblk_revive_miss;
#define GHOST_N 8192
#define GHOST_AT(pc) (((pc) >> 1) & (GHOST_N - 1))
static u32 ghost[2][GHOST_N], ghost_cc[2][GHOST_N];   /* and the code-area generation (krppc_cc_gen) then */

void krblk_i_revive_note(const krblk *b)
{
   ghost[b->cpu][GHOST_AT(b->pc)] = (u32)(b - pool);
   ghost_cc[b->cpu][GHOST_AT(b->pc)] = krppc_cc_gen;
}

void krblk_i_revive_forget(void)
{
   memset(ghost, 0, sizeof(ghost));
}

/* F5 (krblk_revive): the last compiled block discarded at pc on this CPU, taken back as it was when a build here now would
   make the very same block: its slot not taken nor listed by the sweep since (dead, not swept; a flush empties the hints),
   its code there, no jump into it still waiting to be unlinked (in_head), no other block at the entry, and every entry
   still the handler of the same word, the same length (the entry after it not a handler it would take in) and the same
   delay slot. Its own linked jumps lead to live blocks (a discard unlinks the jumps into it), the others are unlinked;
   its jump-cache entry was cleared. So it is the block a compile would give, with its links kept; its entries count in
   the pages again, so a touch discards it as before. */
krblk *blk_revive(int cpu, int area, u32 idx, u32 pc, const opcode_func *code, u32 mask)
{
   const u32 o = ghost[cpu][GHOST_AT(pc)];
   u32 *slot = &table[cpu][area][idx];
   krblk *b;
   u8 f;
   int k;

   if (!o || o >= pool_used || *slot || ghost_cc[cpu][GHOST_AT(pc)] != krppc_cc_gen)
      return NULL;   /* the code area was emptied since (a flush, or a reset of the code area alone) */
   b = &pool[o];
   if (!b->dead || b->swept || !b->code || b->in_head || b->pc != pc || b->cpu != cpu || b->area != area || b->idx != idx)
      return NULL;
   for (k = 0; k < b->n; k++)
   {
      const u16 w = raw_word(area, idx + k);
      if (w != b->insn[k] || code[idx + k] != opcodeTable[w])
      {
         krblk_revive_miss++;
         return NULL;
      }
   }
   f = krblk_flags[b->insn[b->n - 1]];
   if (!(f & KRBLK_END) && b->n < KRBLK_MAX_INSNS && idx + b->n <= mask &&
       code[idx + b->n] == opcodeTable[raw_word(area, idx + b->n)])
   {
      krblk_revive_miss++;   /* a build now would go on */
      return NULL;
   }
   if ((f & KRBLK_DELAY) && idx + b->n <= mask && raw_word(area, idx + b->n) != b->dslot)
   {
      krblk_revive_miss++;
      return NULL;
   }
   ghost[cpu][GHOST_AT(pc)] = 0;
   for (k = 0; k < b->n; k++)
      b->fn[k] = code[idx + k];
   *slot = o;
   blk_pages(b, 1);
   b->dead = 0;
   krblk_revived[cpu]++;
#if KR_MEASURE
   if (UNLIKELY(krwhy_on))
      krwhy_revived(b->cpu, b->area, b->idx, b->end, b->pc);
#endif
   return b;
}
