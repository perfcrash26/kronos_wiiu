/*  Wii U port of Kronos: the code area of the SH-2 to PowerPC recompiler on the Wii U (krppc.c). Generated code runs
    natively in the codegen area the platform layer hands in (krppc_set_host, wiiu/common/codegen_wiiu.c): its
    allocation and commits, the host addresses generated code uses, the codegen-core test of other threads and the
    call of the entry stub. Everything that needs coreinit is here; on x86 krppc_host_sim.c takes its place.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

/* (the system headers before krppc_int.h, whose short names are macros) */
#if defined(__wut__) && !defined(KRPPC_PLAIN_MEMORY)
#include <coreinit/codegen.h>
#include <coreinit/core.h>
#endif
#include "krppc_int.h"

#ifdef BACKEND_WIIU

static const krppc_host_ops *host_ops;
void krppc_set_host(const krppc_host_ops *ops) { host_ops = ops; }
u32 A(const void *p) { return (u32)(uintptr_t)p; }
void mem_sync(void)
{
   vars[0] = (u32)(uintptr_t)HighWram;
   vars[1] = (u32)(uintptr_t)LowWram;
   vars[2] = (u32)(uintptr_t)&lastHWRamBankCol;
}
u32 fn_addr(void *fn, int sig) { (void)sig; return (u32)(uintptr_t)fn; }

int cc_alloc(void)
{
   void *a = NULL;
   uint32_t s = 0;

   vars_init();
   if (!host_ops || !host_ops->area(&a, &s) || !a || s < 0x40000)
      return -1;
   cc_host = (u32 *)a;
   cc_base = (u32)(uintptr_t)a;
   /* all of it (Aroma: 32 MB on the console, 16 MB in Cemu), up to the reach of a relative branch (b: +-32 MB)
      from the last word to the stubs at the start */
   cc_words = s / 4;
   if (cc_words > ((32u << 20) - 4096) / 4)
      cc_words = ((32u << 20) - 4096) / 4;
#if KR_MEASURE
   krprof_map_area(cc_base, cc_words, STUB_WORDS);
#endif
   return 0;
}

void cc_commit(u32 org, const u32 *src, int n)
{
   KRL_TALLY(KRL_C_COMMITS, 1);
   KRL_TALLY(KRL_C_COMMIT_WORDS, (u32)n);
   KRL_TIME(KRL_JIT_COMMIT, host_ops->commit(cc_host + org, src, n));
   if (UNLIKELY(krprof_on) && src == J.buf && org >= STUB_WORDS && J.b)   /* profiler: the code map */
      krprof_map_add(org, (u32)n, (J.b->pc & ~1u) | J.b->cpu, J.pmeta, (u32)J.b->n);
}

int other_thread(void) { return OSGetCoreId() != OSGetCodegenCore(); }

u32 krppc_host_run(SH2_struct *sh, krblk *b)
{
   return ((u32 (*)(SH2_struct *, void *))(cc_host + stub_run))(sh, b->code);
}

#endif
