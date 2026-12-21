/* gxcore log (log.h) and clock (clock.h). */
#include <stdarg.h>
#include <stdio.h>
#include "gxcore/clock.h"
#include "gxcore/log.h"
#ifdef GXC_WIIU
#include <coreinit/debug.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#else
#include <time.h>
#include <unistd.h>
#endif

static void log_default(const char *line)
{
#ifdef GXC_WIIU
	OSReport("%s\n", line);
#else
	fprintf(stderr, "%s\n", line);
#endif
}

static void (*log_fn)(const char *) = log_default;

void gxc_set_log(void (*fn)(const char *line))
{
	log_fn = fn ? fn : log_default;
}

void gxc_log(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	log_fn(buf);
}

uint64_t gxc_now_us(void)
{
#ifdef GXC_WIIU
	return (uint64_t)OSTicksToMicroseconds(OSGetSystemTime());
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
#endif
}

void gxc_sleep_us(uint32_t us)
{
#ifdef GXC_WIIU
	OSSleepTicks(OSMicrosecondsToTicks(us));
#else
	usleep(us);
#endif
}
