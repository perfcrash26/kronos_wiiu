/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Control flow at block ends (bench flow=1), see krflow.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krflow.h"
#include "krblk.h"

int krflow_on;

enum { E_STATIC, E_LENGTH, E_JMP, E_JSR, E_BRAF, E_BSRF, E_RTS, E_RTE, E_HANDLER, E_MID, E_TABLE, E_N };
static const char *const e_name[E_N] = { "static", "length", "jmp", "jsr", "braf", "bsrf", "rts", "rte", "handler",
                                         "mid", "table" };

#define JC_SMALL 1024
#define JC_BIG 4096
#define IC_N 65536
#define RAS_N 8

typedef struct
{
   int pend;            /* E_* of the last block end awaiting its target, -1 none */
   uint32_t site;       /* PC of that jump */
   int pred_ok;         /* rts: the return stack had an entry */
   uint32_t pred;
   uint32_t ras[RAS_N];
   int ras_top, ras_n;
   uint32_t jc_s[JC_SMALL], jc_b[JC_BIG];
} cpu_state;

static cpu_state cs[2];
static uint32_t ic_site[IC_N], ic_tgt[IC_N];
/* counters [cpu] */
static uint64_t ends[2][E_N];
static uint64_t dyn_n[2][E_N], jcs_hit[2][E_N], jcb_hit[2][E_N], ic_hit[2][E_N], ras_hit[2], ras_empty[2];
static uint64_t entries[2], fallback[2], dni_entries[2], mid_left_insns[2];
static uint64_t used_sum[2], hist_n[2][6];   /* block cycles used per entry; instructions per entry 1,2-3,4-7,8-15,16-31,32 */

static int end_kind(uint16_t w)
{
   if ((w & 0xF900) == 0x8900 || (w & 0xE000) == 0xA000)
      return E_STATIC;   /* bt bf bts bfs (0x89 0x8B 0x8D 0x8F), bra bsr */
   switch (w & 0xF0FF)
   {
   case 0x402B: return E_JMP;
   case 0x400B: return E_JSR;
   case 0x0023: return E_BRAF;
   case 0x0003: return E_BSRF;
   case 0x400E: case 0x4007: return E_HANDLER;   /* ldc Rm,SR / ldc.l @Rm+,SR */
   }
   if (w == 0x000B)
      return E_RTS;
   if (w == 0x002B)
      return E_RTE;
   if ((w & 0xFF00) == 0xC300 || w == 0x001B)
      return E_HANDLER;   /* trapa, sleep */
   return E_LENGTH;
}

static int is_call(uint16_t w)
{
   return (w & 0xF000) == 0xB000 || (w & 0xF0FF) == 0x400B || (w & 0xF0FF) == 0x0003;
}

static uint32_t hash32(uint32_t k)
{
   k ^= k >> 16;
   k *= 0x7feb352du;
   k ^= k >> 15;
   return k;
}

/* the unit at pc starts on CPU c: the target of the pending jump */
static void resolve(int c, uint32_t pc)
{
   cpu_state *s = &cs[c];
   const int k = s->pend;
   uint32_t h;

   s->pend = -1;
   if (k < E_JMP || k > E_RTE)
      return;
   dyn_n[c][k]++;
   h = (pc >> 1) & (JC_SMALL - 1);
   if (s->jc_s[h] == pc)
      jcs_hit[c][k]++;
   else
      s->jc_s[h] = pc;
   h = (pc >> 1) & (JC_BIG - 1);
   if (s->jc_b[h] == pc)
      jcb_hit[c][k]++;
   else
      s->jc_b[h] = pc;
   h = hash32(s->site | (uint32_t)c) & (IC_N - 1);
   if (ic_site[h] == (s->site | (uint32_t)c) && ic_tgt[h] == pc)
      ic_hit[c][k]++;
   else
   {
      ic_site[h] = s->site | (uint32_t)c;
      ic_tgt[h] = pc;
   }
   if (k == E_RTS)
   {
      if (!s->pred_ok)
         ras_empty[c]++;
      else if (s->pred == pc)
         ras_hit[c]++;
   }
}

void krflow_note(SH2_struct *sh, const void *bp, int ran, uint32_t c0)
{
   const krblk *b = (const krblk *)bp;
   const int c = sh->isslave ? 1 : 0;
   cpu_state *s = &cs[c];
   const int32_t slack = (int32_t)(sh->target_cycles - c0);
   const uint32_t used = sh->cycles - c0;
   int k, h;

   resolve(c, b->pc);
   entries[c]++;
   if (slack <= 0)
      dni_entries[c]++;   /* entered on doNotInterrupt past the deadline */
   else if ((int32_t)used >= slack)
      fallback[c]++;
   used_sum[c] += used;
   h = b->n <= 1 ? 0 : b->n <= 3 ? 1 : b->n <= 7 ? 2 : b->n <= 15 ? 3 : b->n < 32 ? 4 : 5;
   hist_n[c][h]++;
   if (ran < b->n)
   {
      ends[c][E_MID]++;
      mid_left_insns[c] += (uint64_t)(b->n - ran);
      return;
   }
   {
      const uint16_t w = b->insn[b->n - 1];
      const uint32_t at = b->pc + 2 * (uint32_t)(b->n - 1);
      k = end_kind(w);
      ends[c][k]++;
      if (is_call(w))
      {
         s->ras_top = (s->ras_top + 1) & (RAS_N - 1);
         s->ras[s->ras_top] = at + 4;
         if (s->ras_n < RAS_N)
            s->ras_n++;
      }
      if (k >= E_JMP && k <= E_RTE)
      {
         s->pend = k;
         s->site = at;
         s->pred_ok = 0;
         if (k == E_RTS)
         {
            if (s->ras_n)
            {
               s->pred_ok = 1;
               s->pred = s->ras[s->ras_top];
               s->ras_top = (s->ras_top - 1) & (RAS_N - 1);
               s->ras_n--;
            }
         }
      }
   }
}

void krflow_note_table(SH2_struct *sh, uint32_t pc)
{
   const int c = sh->isslave ? 1 : 0;
   resolve(c, pc & ~1u);
   ends[c][E_TABLE]++;
}

void krflow_begin(void)
{
   memset(ends, 0, sizeof(ends));
   memset(dyn_n, 0, sizeof(dyn_n));
   memset(jcs_hit, 0, sizeof(jcs_hit));
   memset(jcb_hit, 0, sizeof(jcb_hit));
   memset(ic_hit, 0, sizeof(ic_hit));
   memset(ras_hit, 0, sizeof(ras_hit));
   memset(ras_empty, 0, sizeof(ras_empty));
   memset(entries, 0, sizeof(entries));
   memset(fallback, 0, sizeof(fallback));
   memset(dni_entries, 0, sizeof(dni_entries));
   memset(mid_left_insns, 0, sizeof(mid_left_insns));
   memset(used_sum, 0, sizeof(used_sum));
   memset(hist_n, 0, sizeof(hist_n));
}

void krflow_report(const char *label, unsigned frames, void (*line)(const char *))
{
   char l[600];
   const double F = frames ? (double)frames : 1.0;
   int c, k, n;

   for (c = 0; c < 2; c++)
   {
      const char *cn = c ? "s" : "m";
      n = snprintf(l, sizeof(l), "FLOW %s %s ends", label, cn);
      for (k = 0; k < E_N; k++)
         n += snprintf(l + n, sizeof(l) - n, " %s=%.1f", e_name[k], ends[c][k] / F);
      line(l);
      for (k = E_JMP; k <= E_RTE; k++)
         if (dyn_n[c][k])
         {
            snprintf(l, sizeof(l), "FLOW %s %s dyn %s n=%.1f jc1k=%.1f%% jc4k=%.1f%% ic=%.1f%%%s", label, cn, e_name[k],
                     dyn_n[c][k] / F, 100.0 * jcs_hit[c][k] / dyn_n[c][k], 100.0 * jcb_hit[c][k] / dyn_n[c][k],
                     100.0 * ic_hit[c][k] / dyn_n[c][k], "");
            if (k == E_RTS)
            {
               const size_t m = strlen(l);
               snprintf(l + m, sizeof(l) - m, " ras8=%.1f%% ras_empty=%.1f%%", 100.0 * ras_hit[c] / dyn_n[c][k],
                        100.0 * ras_empty[c] / dyn_n[c][k]);
            }
            line(l);
         }
      snprintf(l, sizeof(l), "FLOW %s %s budget entries=%.1f used_cyc_per_entry=%.2f fallback=%.1f (%.2f%%) "
               "overrun_mid=%.1f (%.2f%%) left_insns_per_mid=%.2f dni_entries=%.1f n_hist=%.1f,%.1f,%.1f,%.1f,%.1f,%.1f",
               label, cn, entries[c] / F, entries[c] ? (double)used_sum[c] / entries[c] : 0.0, fallback[c] / F,
               entries[c] ? 100.0 * fallback[c] / entries[c] : 0.0, ends[c][E_MID] / F,
               entries[c] ? 100.0 * ends[c][E_MID] / entries[c] : 0.0,
               ends[c][E_MID] ? (double)mid_left_insns[c] / ends[c][E_MID] : 0.0, dni_entries[c] / F,
               hist_n[c][0] / F, hist_n[c][1] / F, hist_n[c][2] / F, hist_n[c][3] / F, hist_n[c][4] / F, hist_n[c][5] / F);
      line(l);
   }
   krflow_begin();
}
