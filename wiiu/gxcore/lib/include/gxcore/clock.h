/* gxcore clock: CPU time for stats and timeouts. Any thread. */
#ifndef GXCORE_CLOCK_H
#define GXCORE_CLOCK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

uint64_t gxc_now_us(void);		/* monotonic microseconds (Wii U: OSGetSystemTime) */
void gxc_sleep_us(uint32_t us);

#ifdef __cplusplus
}
#endif
#endif
