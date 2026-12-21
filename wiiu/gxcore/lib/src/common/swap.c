/* gxcore swap (swap.h). */
#include "gxcore/swap.h"

void gxc_copy_swap32(void *dst, const void *src, size_t bytes)
{
	uint32_t *o = (uint32_t *)dst;
	const uint32_t *in = (const uint32_t *)src;
	size_t i, n = bytes / 4;
	for (i = 0; i < n; i++)
		o[i] = __builtin_bswap32(in[i]);
}

void gxc_copy_swap16(void *dst, const void *src, size_t bytes)
{
	uint16_t *o = (uint16_t *)dst;
	const uint16_t *in = (const uint16_t *)src;
	size_t i, n = bytes / 2;
	for (i = 0; i < n; i++)
		o[i] = __builtin_bswap16(in[i]);
}
