/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* Log of the Wii U frontends, see log_wiiu.h */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <nn/ac.h>
#include <whb/log.h>
#include <whb/log_cafe.h>
#include <whb/log_udp.h>
#include "log_wiiu.h"

static OSTime t_start;
static int udp_up;
static FILE *sd_file;	/* log_wiiu_sd_open: measurement lines to the card */
static OSMutex sd_lock;

void log_wiiu_open(void)
{
	WHBLogCafeInit();
	t_start = OSGetSystemTime();
}

void log_wiiu_net(int wait_ms)
{
	uint32_t ip = 0;
	int ms = 0;
	ACInitialize();
	ACConnect();
	while (NNResult_IsFailure(ACGetAssignedAddress(&ip)) || !ip) {
		if (ms >= wait_ms)
			break;
		OSSleepTicks(OSMillisecondsToTicks(250));
		ms += 250;
	}
	WHBLogUdpInit();
	udp_up = 1;
}

void log_wiiu_close(void)
{
	if (udp_up)
		WHBLogUdpDeinit();
	WHBLogCafeDeinit();
}

void blog(const char *fmt, ...)
{
	char buf[1000];
	va_list ap;
	uint64_t t = (uint64_t)OSTicksToMicroseconds(OSGetSystemTime() - t_start);
	int n = snprintf(buf, sizeof(buf), "[kronos +%u.%03u] ", (unsigned)(t / 1000000), (unsigned)(t / 1000 % 1000));
	va_start(ap, fmt);
	vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
	va_end(ap);
	n = (int)strlen(buf);
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = 0;
	for (n = 0; buf[n]; n++)	/* the Cafe console takes the line as a format string */
		if (buf[n] == '%')
			buf[n] = '/';
	WHBLogPrint(buf);
	if (sd_file) {	/* measurement lines also to the card: UDP drops lines when the shared log is busy */
		static const char *const keep[] = { "RUN_START", "RESULT", "STATS", "LEDGER", "CORES", "GPU ", "GXR ", "VREC ",
						    "samp ", "SH2BLK", "SH2PPC", "FRAME", "EXIT" };
		const char *msg = strstr(buf, "] ");
		unsigned k;
		msg = msg ? msg + 2 : buf;
		for (k = 0; k < sizeof(keep) / sizeof(keep[0]); k++)
			if (!strncmp(msg, keep[k], strlen(keep[k]))) {
				OSLockMutex(&sd_lock);
				if (sd_file) {
					fputs(buf, sd_file);
					fputc('\n', sd_file);
				}
				OSUnlockMutex(&sd_lock);
				break;
			}
	}
}

void log_wiiu_sd_open(const char *path)
{
	OSInitMutex(&sd_lock);
	sd_file = fopen(path, "a");
}

void log_wiiu_sd_close(void)
{
	FILE *f;
	if (!sd_file)
		return;
	OSLockMutex(&sd_lock);
	f = sd_file;
	sd_file = NULL;
	OSUnlockMutex(&sd_lock);
	fflush(f);
	fsync(fileno(f));	/* a FAT append is lost at a power-off without it */
	fclose(f);
}
