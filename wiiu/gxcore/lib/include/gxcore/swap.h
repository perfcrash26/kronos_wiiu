/* gxcore swap: byte order. GX2 reads uniform blocks, attributes (GX2_ENDIAN_SWAP_NONE) and textures as
 * little-endian words (docs/gx2-facts.md); the Wii U CPU is big-endian. Pure functions, any thread. */
#ifndef GXCORE_SWAP_H
#define GXCORE_SWAP_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

static inline uint32_t gxc_bswap32(uint32_t v) { return __builtin_bswap32(v); }
static inline uint16_t gxc_bswap16(uint16_t v) { return __builtin_bswap16(v); }

/* dst[i] = bswap32(src[i]) for bytes / 4 words (bytes: a multiple of 4; the tail is ignored). dst == src is allowed,
 * partial overlap is not. Native words -> GPU uniform-block words: GX2's uniform blocks (std140) are read this way. */
void gxc_copy_swap32(void *dst, const void *src, size_t bytes);
/* the same for 16-bit units (bytes: a multiple of 2) */
void gxc_copy_swap16(void *dst, const void *src, size_t bytes);

#ifdef __cplusplus
}
#endif
#endif
