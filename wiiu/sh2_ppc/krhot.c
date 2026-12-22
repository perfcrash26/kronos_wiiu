/*  Wii U port of Kronos: block hotness (the contract is in krhot.h).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include <stdlib.h>
#include <string.h>
#include "krhot.h"

#if KR_MEASURE
int krhot_on;
#endif
uint32_t *krhot_cnt;
uint32_t krhot_lost;

#define EMPTY 0xFFFFFFFFu
#define MODE (krhot_cnt ? (exact_seen ? "tier1+c" : "tier1") : "exact")

/* what each pool slot holds: the block its counter belongs to (key EMPTY: none) */
typedef struct
{
   uint32_t key;
   uint16_t n;
   uint8_t area;
   uint8_t ds;
   uint16_t insn[KRBLK_MAX_INSNS + 1];
} slot_info;

static uint32_t nslots;
static slot_info *slots;
static krhot_pc *pcs;            /* open addressing, KRHOT_MAX_PCS entries */
static uint32_t npcs;
static int exact_seen;

/* exact mode (cores 10/11): control-flow edges between consecutive units of a CPU */
#define EDGES (1u << 17)
typedef struct
{
   uint32_t src, dst;   /* src: key of the block that ran to its end; dst: (pc & ~1) | cpu of what ran next */
   uint64_t n;
} edge;
static edge *edges;
static uint32_t nedges, edges_lost;
static uint32_t last_key[2] = { EMPTY, EMPTY };   /* the block that just ran to its end, per CPU */
static uint64_t partial[2], table_runs[2];

static uint32_t hash32(uint32_t k)
{
   k ^= k >> 16;
   k *= 0x7feb352du;
   k ^= k >> 15;
   k *= 0x846ca68bu;
   k ^= k >> 16;
   return k;
}

static int tables(void)
{
   if (!pcs)
   {
      uint32_t i;
      pcs = (krhot_pc *)malloc(KRHOT_MAX_PCS * sizeof(krhot_pc));
      if (!pcs)
         return 0;
      for (i = 0; i < KRHOT_MAX_PCS; i++)
         pcs[i].key = EMPTY;
      npcs = 0;
   }
   return 1;
}

static krhot_pc *pc_entry(uint32_t key, int add)
{
   uint32_t h, i;

   if (!tables())
      return NULL;
   h = hash32(key) & (KRHOT_MAX_PCS - 1);
   for (i = 0; i < KRHOT_MAX_PCS; i++, h = (h + 1) & (KRHOT_MAX_PCS - 1))
   {
      krhot_pc *e = &pcs[h];
      if (e->key == key)
         return e;
      if (e->key == EMPTY)
      {
         if (!add || npcs >= KRHOT_MAX_PCS - KRHOT_MAX_PCS / 8)
            break;
         memset(e, 0, sizeof(*e));
         e->key = key;
         npcs++;
         return e;
      }
   }
   if (add)
      krhot_lost++;
   return NULL;
}

static void set_words(uint16_t *dst, const krblk *b)
{
   memcpy(dst, b->insn, b->n * sizeof(uint16_t));
   dst[b->n] = (b->end - b->idx) > b->n ? b->dslot : 0;
}

static void fold_slot(uint32_t s)
{
   slot_info *si = &slots[s];
   if (si->key != EMPTY && krhot_cnt[s])
   {
      krhot_pc *e = pc_entry(si->key, 1);
      if (e)
      {
         e->entries += krhot_cnt[s];
         e->n = si->n;
         e->area = si->area;
         e->ds = si->ds;
         memcpy(e->insn, si->insn, sizeof(e->insn));
      }
   }
   krhot_cnt[s] = 0;
}

static uint32_t key_of(const krblk *b)
{
   return (b->pc & ~1u) | b->cpu;
}

uint32_t *krhot_bind(uint32_t slot, const krblk *b)
{
   u32 bytes;
   slot_info *si;

   if (!krhot_on)
      return NULL;
   if (!krhot_cnt)
   {
      krblk_pool_base(&bytes);
      nslots = bytes / sizeof(krblk);
      krhot_cnt = (uint32_t *)calloc(nslots, sizeof(uint32_t));
      slots = (slot_info *)malloc(nslots * sizeof(slot_info));
      if (!krhot_cnt || !slots)
      {
         free(krhot_cnt);
         free(slots);
         krhot_cnt = NULL;
         slots = NULL;
         return NULL;   /* no memory: blocks get no counter */
      }
      memset(slots, 0xFF, nslots * sizeof(slot_info));
   }
   if (slot >= nslots)
      return NULL;
   fold_slot(slot);
   si = &slots[slot];
   si->key = key_of(b);
   si->n = b->n;
   si->area = b->area;
   si->ds = (b->end - b->idx) > b->n;
   set_words(si->insn, b);
   return &krhot_cnt[slot];
}

void krhot_fold_all(void)
{
   uint32_t s;
   if (!krhot_cnt)
      return;
   for (s = 0; s < nslots; s++)
      if (krhot_cnt[s])
         fold_slot(s);
}

uint32_t krhot_entries(const krblk *b)
{
   const krblk *pool = krblk_pool_base(NULL);
   const uint32_t s = (uint32_t)(b - pool);
   if (!krhot_cnt || !pool || s >= nslots || slots[s].key != key_of(b))
      return 0;
   return krhot_cnt[s];
}

const krhot_pc *krhot_get(int cpu, uint32_t pc)
{
   return pcs ? pc_entry((pc & ~1u) | (uint32_t)(cpu ? 1 : 0), 0) : NULL;
}

/* ---- exact mode (cores 10/11) ---- */

static void edge_add(uint32_t src, uint32_t dst)
{
   uint32_t h, i;
   if (!edges)
   {
      edges = (edge *)malloc(EDGES * sizeof(edge));
      if (!edges)
         return;
      for (i = 0; i < EDGES; i++)
         edges[i].src = EMPTY;
      nedges = 0;
   }
   h = hash32(src * 31u ^ dst) & (EDGES - 1);
   for (i = 0; i < EDGES; i++, h = (h + 1) & (EDGES - 1))
   {
      edge *e = &edges[h];
      if (e->src == src && e->dst == dst)
      {
         e->n++;
         return;
      }
      if (e->src == EMPTY)
      {
         if (nedges >= EDGES - EDGES / 8)
            break;
         e->src = src;
         e->dst = dst;
         e->n = 1;
         nedges++;
         return;
      }
   }
   edges_lost++;
}

void krhot_note(SH2_struct *sh, const krblk *b, int ran)
{
   const int c = sh->isslave ? 1 : 0;
   const uint32_t key = key_of(b);
   krhot_pc *e = pc_entry(key, 1);

   exact_seen = 1;
   if (last_key[c] != EMPTY)
      edge_add(last_key[c], key);
   if (e)
   {
      e->entries++;
      e->x += (uint64_t)ran + (ran == b->n && (b->end - b->idx) > b->n ? 1 : 0);   /* + the delay slot */
      e->n = b->n;
      e->area = b->area;
      e->ds = (b->end - b->idx) > b->n;
      if (!e->insn[0])
         set_words(e->insn, b);
   }
   if (ran == b->n)
      last_key[c] = key;
   else
   {
      last_key[c] = EMPTY;   /* left mid-block (slice end, a handler changed PC): no edge from it */
      partial[c]++;
   }
}

void krhot_note_table(SH2_struct *sh, uint32_t pc)
{
   const int c = sh->isslave ? 1 : 0;
   exact_seen = 1;
   table_runs[c]++;
   if (last_key[c] != EMPTY)
      edge_add(last_key[c], (pc & ~1u) | (uint32_t)c);
   last_key[c] = EMPTY;
}

/* ---- window, report, dump ---- */

void krhot_begin(void)
{
   uint32_t i;
   krhot_fold_all();
   if (pcs)
      for (i = 0; i < KRHOT_MAX_PCS; i++)
         if (pcs[i].key != EMPTY)
         {
            pcs[i].entries = 0;
            pcs[i].x = 0;
         }
   if (edges)
      for (i = 0; i < EDGES; i++)
         edges[i].n = 0;
   krhot_lost = edges_lost = 0;
   partial[0] = partial[1] = table_runs[0] = table_runs[1] = 0;
}

static uint64_t weight(const krhot_pc *e)
{
   return e->x ? e->x : e->entries * (e->n + e->ds);   /* exact where the C loop ran it, else the tier-1 bound */
}

static int cmp_w(const void *a, const void *b)
{
   const uint64_t x = weight(*(const krhot_pc *const *)a), y = weight(*(const krhot_pc *const *)b);
   return x < y ? 1 : x > y ? -1 : 0;
}

static int cmp_e(const void *a, const void *b)
{
   const uint64_t x = (*(const krhot_pc *const *)a)->entries, y = (*(const krhot_pc *const *)b)->entries;
   return x < y ? 1 : x > y ? -1 : 0;
}

/* every PC with entries, sorted by cmp (the caller frees) */
static const krhot_pc **sorted(int (*cmp)(const void *, const void *), uint32_t *count)
{
   const krhot_pc **v;
   uint32_t i, n = 0;
   krhot_fold_all();
   *count = 0;
   if (!pcs || !(v = (const krhot_pc **)malloc((npcs + 1) * sizeof(*v))))
      return NULL;
   for (i = 0; i < KRHOT_MAX_PCS; i++)
      if (pcs[i].key != EMPTY && pcs[i].entries)
         v[n++] = &pcs[i];
   qsort(v, n, sizeof(*v), cmp);
   *count = n;
   return v;
}

int krhot_top(const krhot_pc **out, int k)
{
   uint32_t n, i;
   const krhot_pc **v = sorted(cmp_w, &n);
   if (!v)
      return 0;
   for (i = 0; i < n && (int)i < k; i++)
      out[i] = v[i];
   free(v);
   return (int)i;
}

/* how many of the first entries of v cover 50 / 90 / 99 % of the total of f */
static void cover(const krhot_pc **v, uint32_t n, uint64_t (*f)(const krhot_pc *), uint32_t c[3], uint64_t *tot)
{
   static const int pct[3] = { 50, 90, 99 };
   uint64_t t = 0, run = 0;
   uint32_t i;
   int k = 0;
   for (i = 0; i < n; i++)
      t += f(v[i]);
   c[0] = c[1] = c[2] = 0;
   for (i = 0; i < n && k < 3; i++)
   {
      run += f(v[i]);
      while (k < 3 && run * 100 >= t * (uint64_t)pct[k])
         c[k++] = i + 1;
   }
   *tot = t;
}

static uint64_t f_entries(const krhot_pc *e) { return e->entries; }

void krhot_report(const char *label, unsigned frames, void (*line)(const char *))
{
   char l[400];
   uint32_t n, i, ce[3], ci[3];
   uint64_t te, ti;
   const double F = frames ? (double)frames : 1.0;
   const krhot_pc **v = sorted(cmp_e, &n);

   if (!v)
   {
      snprintf(l, sizeof(l), "HOT %s none (hot=1 not set, or no blocks)", label);
      line(l);
      return;
   }
   cover(v, n, f_entries, ce, &te);
   qsort(v, n, sizeof(*v), cmp_w);
   cover(v, n, weight, ci, &ti);
   snprintf(l, sizeof(l), "HOT %s sum frames=%u pcs=%u lost=%u mode=%s entries=%.0f/f insns=%.0f/f "
            "by_entries n50=%u n90=%u n99=%u by_insns n50=%u n90=%u n99=%u partial=%.1f/f table=%.1f/f edges=%u/%u",
            label, frames, n, krhot_lost, MODE, te / F, ti / F, ce[0], ce[1], ce[2], ci[0], ci[1],
            ci[2], (partial[0] + partial[1]) / F, (table_runs[0] + table_runs[1]) / F, nedges, edges_lost);
   line(l);
   for (i = 0; i < n && i < 20; i++)
   {
      const krhot_pc *e = v[i];
      snprintf(l, sizeof(l), "HOT %s top %u %s pc=%08x n=%u entries=%.1f/f insns=%.0f/f share=%.2f%%", label, i + 1,
               (e->key & 1) ? "s" : "m", (unsigned)(e->key & ~1u), e->n, e->entries / F, weight(e) / F,
               ti ? 100.0 * weight(e) / ti : 0.0);
      line(l);
   }
   free(v);
}

void krhot_dump(FILE *f, const char *label, unsigned frames)
{
   uint32_t n, i;
   const krhot_pc **v = sorted(cmp_w, &n);
   fprintf(f, "HOTDUMP label=%s frames=%u mode=%s pcs=%u lost=%u edges=%u edges_lost=%u partial_m=%llu partial_s=%llu "
           "table_m=%llu table_s=%llu\n", label, frames, MODE, n, krhot_lost, nedges, edges_lost,
           (unsigned long long)partial[0], (unsigned long long)partial[1], (unsigned long long)table_runs[0],
           (unsigned long long)table_runs[1]);
   for (i = 0; v && i < n; i++)
   {
      const krhot_pc *e = v[i];
      int k;
      fprintf(f, "B %u %08x %u %u %u %llu %llu ", (unsigned)(e->key & 1), (unsigned)(e->key & ~1u), e->n, e->ds, e->area,
              (unsigned long long)e->entries, (unsigned long long)e->x);
      for (k = 0; k <= e->n && k <= KRBLK_MAX_INSNS; k++)
         fprintf(f, "%s%04x", k ? "," : "", e->insn[k]);
      fputc('\n', f);
   }
   free(v);
   if (edges)
      for (i = 0; i < EDGES; i++)
         if (edges[i].src != EMPTY && edges[i].n)
            fprintf(f, "E %u %08x %08x %llu\n", (unsigned)(edges[i].src & 1), (unsigned)(edges[i].src & ~1u),
                    (unsigned)(edges[i].dst & ~1u), (unsigned long long)edges[i].n);
   fprintf(f, "HOTDUMP end\n");
}

uint64_t krhot_total(uint64_t *entries)
{
   uint64_t t = 0, e = 0;
   uint32_t i;
   krhot_fold_all();
   if (pcs)
      for (i = 0; i < KRHOT_MAX_PCS; i++)
         if (pcs[i].key != EMPTY)
         {
            t += weight(&pcs[i]);
            e += pcs[i].entries;
         }
   if (entries)
      *entries = e;
   return t;
}
