/*  Wii U port of Kronos: the code area of the SH-2 to PowerPC recompiler on hosts that are not the Wii U (krppc.c).
    The generated PowerPC code lives in plain memory and runs in the simulator of krppc_sim.c: the made-up address
    map (code, stack, Work RAM, context, the variables generated code reads), the per-word tags, kinds and owners
    of the cost measure and the event counters (krppc_probe_fold), the emulation-thread test and the call of the
    entry stub through the simulator.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

/* (the system headers before krppc_int.h, whose short names are macros) */
#if !defined(__wut__)
#include <pthread.h>
#endif
#include "krppc_int.h"

#ifndef BACKEND_WIIU

void krppc_set_host(const krppc_host_ops *ops) { (void)ops; }

#define SIM_CODE_BASE  0x30000000u
#define SIM_POOL_BASE  0x40000000u   /* room for a 65536-block pool of 64-bit krblk (~27 MB; 0x24000000 is taken) */
#define SIM_STACK_BASE 0x25000000u
#define SIM_HW_BASE    0x20000000u
#define SIM_LW_BASE    0x21000000u
#define SIM_VARS_BASE  0x24000000u
#define SIM_ROWHW_BASE 0x24100000u
#define SIM_ROWLW_BASE 0x24200000u
#define SIM_CODEPG_BASE 0x24300000u
#define SIM_STOP_BASE  0x24400000u
#define SIM_M0CNT_BASE 0x24500000u
#define SIM_PROF_BASE  0x24600000u   /* profiler: krprof_exit, krprof_blk, krprof_gen_sp, krprof_gi */
#define SIM_JC_BASE    0x24707FF8u   /* krppc_jc: the two tables' low halves at both ends of a signed offset */
#define SIM_POLL_BASE  0x24800000u   /* F4L: krppc_poll_snap, krppc_poll_closed, krppc_poll_sum (krppc_branch.c) */
#define SIM_HOT_BASE   0x50000000u   /* block hotness: krhot_cnt, one word per pool slot (krhot.h) */
#define SIM_CTX_BASE   0x10000000u

static u32 sim_stack[0x1000];
static void *sim_ctx[2];
static krblk *sim_pool;
static u32 sim_pool_bytes;   /* a pool made again (another size) may come back at the same address */
static u8 *sim_hw, *sim_lw;
static uint32_t *sim_hot;

static void sim_sync(void)
{
   u32 bytes;
   krblk *p = krblk_pool_base(&bytes);

   if (p != sim_pool || bytes != sim_pool_bytes)
      krppc_sim_region(SIM_POOL_BASE, sim_pool_bytes = bytes, sim_pool = p, KRPPC_SIMR_BYTES);
   if (sim_hw != HighWram)
      krppc_sim_region(SIM_HW_BASE, 0x100000, sim_hw = HighWram, KRPPC_SIMR_T2);
   if (sim_lw != LowWram)
      krppc_sim_region(SIM_LW_BASE, 0x100000, sim_lw = LowWram, KRPPC_SIMR_T2);
   if (krhot_cnt && sim_hot != krhot_cnt)
      krppc_sim_region(SIM_HOT_BASE, bytes / sizeof(krblk) * 4, sim_hot = krhot_cnt, KRPPC_SIMR_WORDS);
}

static u32 sim_ctx_addr(SH2_struct *sh)
{
   const int i = sh->isslave;

   if (sim_ctx[i] != sh)
   {
      sim_ctx[i] = sh;
      krppc_sim_region(SIM_CTX_BASE + i * 0x01000000u, sizeof(SH2_struct), sh, KRPPC_SIMR_CTX);
   }
   return SIM_CTX_BASE + i * 0x01000000u;
}

u32 A(const void *p) { return krppc_sim_addr(p); }
u32 fn_addr(void *fn, int sig) { return krppc_sim_fn(fn, sig); }
void mem_sync(void) { sim_sync(); }

static u8 *cc_tags;
static u16 *cc_kinds;   /* event counters: J.kinds per word of the code area, 0x4000 on a block's first word */
static u32 *cc_owner;   /* the block a word belongs to: pc | cpu, 0 for the stubs */
#if !defined(__wut__)
static pthread_t cc_thread;   /* the thread that made the code cache: the one that runs the emulation */
#endif

int cc_alloc(void)
{
#if !defined(__wut__)
   cc_thread = pthread_self();   /* (cc_ready, the first compile: the emulation thread) */
#endif
   vars_init();
   {   /* KRPPC_SIM_CC_MB=<n>: the code area of the console (32) or Cemu (16) instead of 8 MB (for pool-size counts) */
      const char *e = getenv("KRPPC_SIM_CC_MB");
      const unsigned mb = e && atoi(e) > 0 && atoi(e) <= 32 ? (unsigned)atoi(e) : 8u;
      cc_words = (mb << 20) / 4;
   }
   cc_host = (u32 *)malloc(cc_words * 4);
   cc_tags = (u8 *)calloc(cc_words, 1);
   cc_kinds = (u16 *)calloc(cc_words, sizeof(u16));
   cc_owner = (u32 *)calloc(cc_words, sizeof(u32));
   if (!cc_host || !cc_tags || !cc_kinds || !cc_owner)
      return -1;
   krppc_sim_tags = cc_tags;
   krppc_sim_owner = cc_owner;
   krppc_sim_words = cc_words;
   cc_base = SIM_CODE_BASE;
   krppc_sim_region(SIM_CODE_BASE, cc_words * 4, cc_host, KRPPC_SIMR_CODE);
   krppc_sim_region(SIM_STACK_BASE, sizeof(sim_stack), sim_stack, KRPPC_SIMR_STACK);
   krppc_sim_region(SIM_VARS_BASE + SIM_VARS_OFF, VARS_BYTES, vars, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_ROWHW_BASE, 4, &lastHWRamBankCol, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_ROWLW_BASE, 4, &lastLWRamBankCol, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_CODEPG_BASE, sizeof(krblk_codepg), krblk_codepg, KRPPC_SIMR_BYTES);
   krppc_sim_region(SIM_STOP_BASE, 1, &krppc_stop, KRPPC_SIMR_BYTES);
   krppc_sim_region(SIM_JC_BASE, sizeof(krppc_jc), krppc_jc, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_POLL_BASE, sizeof(krppc_poll_snap), krppc_poll_snap, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_POLL_BASE + 0x100, 4, &krppc_poll_closed, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_POLL_BASE + 0x200, sizeof(krppc_poll_sum), krppc_poll_sum, KRPPC_SIMR_WORDS);
#if KR_MEASURE
   krppc_sim_region(SIM_M0CNT_BASE, sizeof(m0cnt), m0cnt, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE, 4, (void *)&krprof_exit, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE + 0x100, 4, (void *)&krprof_blk, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE + 0x200, 4, (void *)&krprof_gen_sp, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE + 0x300, 8, (void *)krprof_gi, KRPPC_SIMR_WORDS);
#endif
   MEAS_MAP_AREA(SIM_CODE_BASE, cc_words);
   vars[0] = SIM_HW_BASE;
   vars[1] = SIM_LW_BASE;
   vars[2] = SIM_ROWHW_BASE;
   return 0;
}

/* Word dump of the recompiler measurement (bench jitdump=1 with probe=1):
   every distinct compiled block (an image: owner, SH-2 words, its PowerPC words as compiled, unlinked, with tag,
   kind and instruction index per word) and, per word, the instructions the simulator ran there, the stub
   instructions run after it and the calls of C from it, summed over every place the image was committed. */
int krppc_jdump_on;
typedef struct
{
   u32 owner, hash, n, area, ds;
   u16 sh2[KRBLK_MAX_INSNS + 1], nsh2;
   u32 *ppc;
   u8 *tag;
   u16 *kind, *meta;
   u64 *cnt, *stub, *call;
} jd_image;
static jd_image *jd_img;
static u32 jd_n, jd_cap;
#define JD_HASH (1u << 18)
static u32 *jd_tab;        /* image index + 1, open addressing on owner and the words' hash */
static u32 *jd_word_img;   /* per code-area word: image index + 1 */
static u16 *jd_word_off;

static u32 jd_hash_words(const u32 *w, int n)
{
   u32 h = 2166136261u;
   int i;
   for (i = 0; i < n; i++)
      h = (h ^ w[i]) * 16777619u;
   return h;
}

static void jd_commit(u32 org, int n)
{
   const krblk *b = J.b;
   const u32 owner = (b->pc & ~1u) | b->cpu, h = jd_hash_words(J.buf, n) ^ (u32)n * 0x9E3779B9u;
   u32 s, idx = 0;
   int i;

   if (!jd_tab)
   {
      jd_tab = (u32 *)calloc(JD_HASH, sizeof(u32));
      jd_word_img = (u32 *)calloc(cc_words, sizeof(u32));
      jd_word_off = (u16 *)calloc(cc_words, sizeof(u16));
      if (!jd_tab || !jd_word_img || !jd_word_off)
         abort();
   }
   for (i = 0; i < n; i++)
      jd_word_img[org + i] = 0;
   for (s = (owner * 31u ^ h) & (JD_HASH - 1); jd_tab[s]; s = (s + 1) & (JD_HASH - 1))
   {
      const jd_image *m = &jd_img[jd_tab[s] - 1];
      if (m->owner == owner && m->hash == h && m->n == (u32)n && !memcmp(m->ppc, J.buf, n * 4))
      {
         idx = jd_tab[s];
         break;
      }
   }
   if (!idx)
   {
      jd_image *m;
      if (jd_n + 1 >= JD_HASH - JD_HASH / 8)
         return;   /* full: later images are not dumped */
      if (jd_n == jd_cap)
      {
         jd_cap = jd_cap ? jd_cap * 2 : 4096;
         jd_img = (jd_image *)realloc(jd_img, jd_cap * sizeof(jd_image));
         if (!jd_img)
            abort();
      }
      m = &jd_img[jd_n];
      memset(m, 0, sizeof(*m));
      m->owner = owner;
      m->hash = h;
      m->n = (u32)n;
      m->area = b->area;
      m->ds = (b->end - b->idx) > b->n;
      m->nsh2 = (u16)b->n;
      memcpy(m->sh2, b->insn, b->n * sizeof(u16));
      m->sh2[b->n] = m->ds ? b->dslot : 0;
      m->ppc = (u32 *)malloc(n * 4);
      m->tag = (u8 *)malloc(n);
      m->kind = (u16 *)malloc(n * 2);
      m->meta = (u16 *)malloc(n * 2);
      m->cnt = (u64 *)calloc(n, 8);
      m->stub = (u64 *)calloc(n, 8);
      m->call = (u64 *)calloc(n, 8);
      if (!m->ppc || !m->tag || !m->kind || !m->meta || !m->cnt || !m->stub || !m->call)
         abort();
      memcpy(m->ppc, J.buf, n * 4);
      memcpy(m->tag, J.tags, n);
      memcpy(m->kind, J.kinds, n * 2);
      memcpy(m->meta, J.pmeta, n * 2);
      idx = jd_tab[s] = ++jd_n;
   }
   for (i = 0; i < n; i++)
   {
      jd_word_img[org + i] = idx;
      jd_word_off[org + i] = (u16)i;
   }
}

static void jd_fold(u32 w, u64 cnt, u64 stub, u64 call)
{
   jd_image *m;
   u32 o;
   if (!jd_word_img || !jd_word_img[w])
      return;
   m = &jd_img[jd_word_img[w] - 1];
   o = jd_word_off[w];
   m->cnt[o] += cnt;
   m->stub[o] += stub;
   m->call[o] += call;
}

/* the dump: "J <label> frames=<f> images=<n>", per image with instructions run "I <cpu> <pc> <n sh2> <ds> <area>
   <words> <sh2 words,...>" then one line per word "<ppc hex> <tag> <kind hex> <insn index> [<ran> [<stub> [<calls>]]]"
   (zero counts left out from the right), "J end" */
void krppc_jdump(FILE *f, const char *label, unsigned frames)
{
   u32 i, k;
   krppc_probe_fold();
   fprintf(f, "J %s frames=%u images=%u\n", label, frames, jd_n);
   for (i = 0; i < jd_n; i++)
   {
      const jd_image *m = &jd_img[i];
      u64 any = 0;
      for (k = 0; k < m->n; k++)
         any |= m->cnt[k];
      if (!any)
         continue;
      fprintf(f, "I %u %08x %u %u %u %u ", (unsigned)(m->owner & 1), (unsigned)(m->owner & ~1u), m->nsh2, m->ds, m->area,
              m->n);
      for (k = 0; k <= m->nsh2; k++)
         fprintf(f, "%s%04x", k ? "," : "", m->sh2[k]);
      fputc('\n', f);
      for (k = 0; k < m->n; k++)
      {
         fprintf(f, "%08x %u %x %u", m->ppc[k], m->tag[k], m->kind[k], m->meta[k] >> 11);
         if (m->cnt[k] | m->stub[k] | m->call[k])
            fprintf(f, " %llu", (unsigned long long)m->cnt[k]);
         if (m->stub[k] | m->call[k])
            fprintf(f, " %llu", (unsigned long long)m->stub[k]);
         if (m->call[k])
            fprintf(f, " %llu", (unsigned long long)m->call[k]);
         fputc('\n', f);
      }
   }
   fprintf(f, "J end\n");
}

/* codegen golden (H13, wiiu/tests/krppc case_h13.c): every block or stub image as committed, unlinked */
krppc_commit_fn krppc_sim_commit_hook;
u32 krppc_sim_stub_words, krppc_sim_stub_fns;

void cc_commit(u32 org, const u32 *src, int n)
{
   if (src == J.buf && org == 0)
   {
      krppc_sim_stub_words = (u32)n;
      krppc_sim_stub_fns = (u32)krppc_sim_fn_count();
   }
   if (krppc_sim_commit_hook && src == J.buf)
      krppc_sim_commit_hook(org, org ? J.b : NULL, J.buf, J.tags, J.kinds, J.pmeta, n);
   KRL_TALLY(KRL_C_COMMITS, 1);
   KRL_TALLY(KRL_C_COMMIT_WORDS, (u32)n);
   memcpy(cc_host + org, src, n * 4);
   if (krppc_jdump_on && src == J.buf && org >= STUB_WORDS && J.b && n)
      jd_commit(org, n);
   if (src == J.buf)
   {
      int i;
      memcpy(cc_tags + org, J.tags, n);
      memcpy(cc_kinds + org, J.kinds, n * sizeof(u16));
      for (i = 0; i < n; i++)
         cc_owner[org + i] = org >= STUB_WORDS && J.b ? ((J.b->pc & ~1u) | J.b->cpu) : 0;
      if (org >= STUB_WORDS && n)
         cc_kinds[org] |= 0x4000;
   }
   MEAS_MAP_ADD(src, org, n);
}

/* event counters: the simulator's per-word counts into krprobe's per-block / per-kind sums (before the code
   area is reset, and for the report) */
void krppc_probe_fold(void)
{
#if KR_MEASURE
   u32 w;
   if (!krppc_sim_wcount || cc_state != 1)
      return;
   for (w = STUB_WORDS; w < cc_used; w++)
      if (cc_owner[w] && (krppc_sim_wcount[w] | krppc_sim_wstub[w] | krppc_sim_wcall[w]))
      {
         krp_jit_word(cc_owner[w], cc_kinds[w] & 0xFF, (cc_kinds[w] & 0x8000) != 0, (cc_kinds[w] & 0x4000) != 0,
                      krppc_sim_wcount[w], krppc_sim_wstub[w], krppc_sim_wcall[w]);
         if (krppc_jdump_on)
            jd_fold(w, krppc_sim_wcount[w], krppc_sim_wstub[w], krppc_sim_wcall[w]);
      }
   memset(krppc_sim_wcount, 0, cc_words * sizeof(u32));
   memset(krppc_sim_wstub, 0, cc_words * sizeof(u32));
   memset(krppc_sim_wcall, 0, cc_words * sizeof(u32));
   krp_jit_mem(0, 0, krppc_sim_mem[0][0]);
   krp_jit_mem(0, 1, krppc_sim_mem[0][1]);
   krp_jit_mem(1, 0, krppc_sim_mem[1][0]);
   krp_jit_mem(1, 1, krppc_sim_mem[1][1]);
   memset(krppc_sim_mem, 0, sizeof(krppc_sim_mem));
#endif
}

#if !defined(__wut__)
int other_thread(void) { return !pthread_equal(pthread_self(), cc_thread); }
#else
int other_thread(void) { return 0; }
#endif

u32 krppc_host_run(SH2_struct *sh, krblk *b)
{
   return krppc_sim_run(cc_base + stub_run * 4, sim_ctx_addr(sh), (u32)(uintptr_t)b->code, 0);
}

#endif
