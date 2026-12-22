/*  Wii U port of Kronos: the measurement hooks of the SH-2 to PowerPC recompiler, one macro per place. The emitters
    name the hook; what it records and the code it emits are here and in krppc_meas.c.
    What measures: the simulator's cost tags and instruction kinds (x86, KRPPC_SIM; krprobe.h, bench probe=1), the
    profiler's code map, exit sites, block marker and instruction count (krprof.h), block hotness (krhot.h), the
    ledger's count-loop counters (krledger.h).
    KR_MEASURE=0 (the release player): the hooks are empty, but for the tags and kinds of the simulator on x86, and
    generated code has the same words as a measurement build with everything off (golden H13).

    Part of krppc_int.h. This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#ifndef KRPPC_MEAS_H
#define KRPPC_MEAS_H

#if KR_MEASURE || defined(KRPPC_SIM)
#define MEAS_META 1   /* every word gets its tag and profile meta */
#endif

#ifndef KRPPC_SIM
enum { KRPPC_TAG_STUB, KRPPC_TAG_BODY, KRPPC_TAG_TEST, KRPPC_TAG_MEM, KRPPC_TAG_CALL };
#endif

#ifdef KRPPC_SIM
#define MEAS_KIND(k) (J.kcur = (u16)(k))
#else
#define MEAS_KIND(k) ((void)0)
#endif

#ifdef MEAS_META
void krppc_meas_word(u32 insn);
/* the words from here on: KRPPC_TAG_* */
#define TAG(t)           (J.tag = KRPPC_TAG_##t)
/* word J.P is emitted */
#define MEAS_WORD(insn)  krppc_meas_word(insn)
/* a block starts; its instruction i (of kind k) starts; the exits and slow paths start; the out-of-line record r */
#define MEAS_START()     (J.pcur = 0)
#define MEAS_INSN(k, i)  (MEAS_KIND(0x8000 | ((k) & 0xFF)), J.pcur = (u16)(((k) & 0xFF) | ((i) << 11)))
#define MEAS_OUTLINE()   MEAS_KIND(0)
#define MEAS_COLD(r)     (J.pcur = (r)->pmeta)
/* the record c was made; its exit has another cause than its type says (KRX_*) */
#define MEAS_COLD_NEW(c)      ((c)->pmeta = J.pcur, (c)->pcause = krppc_meas_cause((c)->type))
#define MEAS_CAUSE(c, cause)  ((c)->pcause = (cause))
static INLINE u8 krppc_meas_cause(int type)
{
   return type == EXIT_PC ? KRX_TEST : type == EXIT_MEM ? KRX_HTEST : type == EXIT_LINK ? KRX_LINK :
          type == RTS_TAIL ? KRX_RTSTAIL : (type == DELAY_FETCH || type == DELAY_RUN) ? KRX_DELAY : KRX_NONE;
}
#else
#define TAG(t)                ((void)0)
#define MEAS_WORD(insn)       ((void)0)
#define MEAS_START()          ((void)0)
#define MEAS_INSN(k, i)       ((void)0)
#define MEAS_OUTLINE()        ((void)0)
#define MEAS_COLD(r)          ((void)0)
#define MEAS_COLD_NEW(c)      ((void)0)
#define MEAS_CAUSE(c, cause)  ((void)(c))
#endif

#if KR_MEASURE
u32 *krppc_meas_hot(const krblk *b);
void krppc_meas_stub_frame(void);
void krppc_meas_map_stubs(void);
void krppc_meas_entry(const krblk *b);
void krppc_meas_exit(int cause);
void krppc_meas_count_loop(int cnt);
void krppc_meas_fold(void);
/* ledger counters of generated code (count loops collapsed, iterations), folded into krl_cnt after a run */
extern u32 krppc_m0cnt[2];
#define m0cnt krppc_m0cnt
/* compile: the block's hotness counter (before mem_sync: the x86 simulator maps the counters there), or NULL; then
   what this block carries */
#define MEAS_HOT(b)           (UNLIKELY(krhot_on) ? krppc_meas_hot(b) : NULL)
#define MEAS_BLOCK(h)         (J.prof = krprof_on, J.hot = (h) ? A(h) : 0)
/* generated code: the frame of the entry stub; a block's entry; an exit (its site and cause); a collapsed count loop
   of cnt (a register) iterations */
#define MEAS_STUB_FRAME()     do { if (krprof_on) krppc_meas_stub_frame(); } while (0)
#define MEAS_ENTRY(b)         do { if (J.prof | J.hot) krppc_meas_entry(b); } while (0)
#define MEAS_EXIT(cause)      do { if (J.prof) krppc_meas_exit(cause); } while (0)
#define MEAS_COUNT_LOOP(cnt)  do { if (krl_on) krppc_meas_count_loop(cnt); } while (0)
/* krppc_run: around the generated code (an exit through a block compiled without the profile leaves 0) */
#define MEAS_RUN_BEGIN()      do { if (UNLIKELY(krprof_on)) { krprof_exit = 0; krprof_in_gen = 1; } } while (0)
#define MEAS_RUN_END()        do { krprof_in_gen = 0; if (UNLIKELY(krl_on) && m0cnt[0]) krppc_meas_fold(); } while (0)
/* the profiler's code map: the area, the stubs, a block's words committed at org, the area emptied */
#define MEAS_MAP_AREA(base, words)  krprof_map_area(base, words, STUB_WORDS)
#define MEAS_MAP_STUBS()      krppc_meas_map_stubs()
#define MEAS_MAP_ADD(src, org, n) \
   do { \
      if (UNLIKELY(krprof_on) && (src) == J.buf && (org) >= STUB_WORDS && J.b) \
         krprof_map_add(org, (u32)(n), (J.b->pc & ~1u) | J.b->cpu, J.pmeta, (u32)J.b->n); \
   } while (0)
#define MEAS_MAP_RESET()      krprof_map_reset()
#else
#define MEAS_HOT(b)           NULL
#define MEAS_BLOCK(h)         ((void)(h))
#define MEAS_STUB_FRAME()     ((void)0)
#define MEAS_ENTRY(b)         ((void)0)
#define MEAS_EXIT(cause)      ((void)0)
#define MEAS_COUNT_LOOP(cnt)  ((void)0)
#define MEAS_RUN_BEGIN()      ((void)0)
#define MEAS_RUN_END()        ((void)0)
#define MEAS_MAP_AREA(base, words)  ((void)0)
#define MEAS_MAP_STUBS()      ((void)0)
#define MEAS_MAP_ADD(src, org, n)   ((void)0)
#define MEAS_MAP_RESET()      ((void)0)
#endif

#endif
