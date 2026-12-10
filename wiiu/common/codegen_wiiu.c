/* Wii U port of Kronos (GPL-2.0-or-later): the codegen area for the SH-2 recompiler
 * (wiiu/sh2_ppc/krppc.h, krppc_set_host). From our Yabause Wii U port (wiiu/common/codegen_wiiu.c
 * there), whose handling follows nulldc_wiiu's wiiu/codegen_wiiu.cpp.
 * Generated code may be written and run on the codegen core only (the console hangs otherwise), and the area is
 * either writable or executable: every write switches it to RW, copies, flushes the data cache, switches back
 * to RX and invalidates the instruction cache for the written range. */
#include <stdint.h>
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/codegen.h>
#include <coreinit/core.h>
#include "codegen_wiiu.h"
#include "log_wiiu.h"

/* = krppc_host_ops of krppc.h (kept here so that this file needs none of the core's headers) */
typedef struct
{
	int (*area)(void **base, uint32_t *bytes);
	void (*commit)(uint32_t *dst, const uint32_t *src, int words);
} host_ops;
void krppc_set_host(const host_ops *ops);

static int cc_rw;

static int area(void **base, uint32_t *bytes)
{
	void *a = NULL;
	uint32_t s = 0;
	OSGetCodegenVirtAddrRange(&a, &s);
	if (!a || !s) {
		blog("[krppc] no codegen area (%p, %u bytes)", a, (unsigned)s);
		return 0;
	}
	if (OSGetCoreId() != OSGetCodegenCore()) {
		blog("[krppc] the emulation runs on core %u, the codegen core is %u: not used", (unsigned)OSGetCoreId(),
		     (unsigned)OSGetCodegenCore());
		return 0;
	}
	cc_rw = 1;	/* the area starts out writable */
	blog("[krppc] codegen area %p, %u KB", a, (unsigned)(s / 1024));
	*base = a;
	*bytes = s;
	return 1;
}

static void commit(uint32_t *dst, const uint32_t *src, int n)
{
	uintptr_t start = (uintptr_t)dst & ~(uintptr_t)31;
	uint32_t len = (uint32_t)((((uintptr_t)(dst + n)) + 31) & ~(uintptr_t)31) - (uint32_t)start;

	if (!cc_rw) {
		if (!OSSwitchSecCodeGenMode(CODEGEN_RW_))
			blog("[krppc] switch to RW failed on core %u", (unsigned)OSGetCoreId());
		cc_rw = 1;
	}
	memcpy(dst, src, n * 4);
	DCFlushRange((void *)start, len);
	if (!OSSwitchSecCodeGenMode(CODEGEN_R_X))
		blog("[krppc] switch to RX failed on core %u", (unsigned)OSGetCoreId());
	cc_rw = 0;
	ICInvalidateRange((void *)start, len);
}

void codegen_wiiu_register(void)
{
	static const host_ops ops = { area, commit };
	krppc_set_host(&ops);
}
