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
static volatile int sd_dirty;	/* lines written since the last flush */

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
						    "samp ", "SH2BLK", "SH2PPC", "FRAME", "EXIT", "SCSPSYNC", "AUD ", "audio:", "HOT ",
						    "REPLAY ", "jitreplay", "MEM ", "census ", "CENSUS ", "HB ", "WATCHDOG", "FLOW ",
						    "RUN_END", "BATTERY" };
		const char *msg = strstr(buf, "] ");
		unsigned k;
		msg = msg ? msg + 2 : buf;
		for (k = 0; k < sizeof(keep) / sizeof(keep[0]); k++)
			if (!strncmp(msg, keep[k], strlen(keep[k]))) {
				OSLockMutex(&sd_lock);
				if (sd_file) {
					fputs(buf, sd_file);
					fputc('\n', sd_file);
					sd_dirty = 1;
				}
				OSUnlockMutex(&sd_lock);
				break;
			}
	}
}

void log_wiiu_sd_open(const char *path)
{
	static int lock_init;
	FILE *f;
	if (!lock_init) {	/* once: the heartbeat thread may hold it later */
		OSInitMutex(&sd_lock);
		lock_init = 1;
	}
	f = fopen(path, "a");
	OSLockMutex(&sd_lock);
	sd_file = f;
	sd_dirty = 0;
	OSUnlockMutex(&sd_lock);
}

void log_wiiu_sd_close(void)
{
	FILE *f;
	if (!sd_file)
		return;
	OSLockMutex(&sd_lock);
	f = sd_file;
	sd_file = NULL;
	sd_dirty = 0;
	OSUnlockMutex(&sd_lock);
	fflush(f);
	fsync(fileno(f));	/* a FAT append is lost at a power-off without it */
	fclose(f);
}

/* ---- heartbeat (log_wiiu.h) ---- */
static OSThread hb_thread __attribute__((aligned(16)));
static uint8_t hb_stack[16 * 1024] __attribute__((aligned(16)));
static volatile int hb_stop, hb_up;
static int hb_period, hb_stall;
static void (*hb_status)(char *buf, unsigned size, unsigned *progress);

static void sd_flush(void)
{
	if (!sd_dirty)
		return;
	OSLockMutex(&sd_lock);
	if (sd_file) {
		fflush(sd_file);
		fsync(fileno(sd_file));	/* a FAT append is lost at a power-off without it */
	}
	sd_dirty = 0;
	OSUnlockMutex(&sd_lock);
}

static int hb_main(int argc, const char **argv)
{
	char st[300];
	unsigned prog = 0, last = ~0u;
	int s = 0, same = 0, n = 0;
	(void)argc;
	(void)argv;
	while (!hb_stop) {
		OSSleepTicks(OSMillisecondsToTicks(1000));	/* 1 s steps: a stop is seen at once */
		if (hb_stop || ++s < hb_period)
			continue;
		s = 0;
		st[0] = 0;
		hb_status(st, sizeof(st), &prog);
		same = prog == last ? same + hb_period : 0;
		last = prog;
		blog("HB %d %s", ++n, st);
		if (same >= hb_stall)
			blog("WATCHDOG no progress for %d s: %s", same, st);
		sd_flush();
	}
	return 0;
}

void log_wiiu_heartbeat_start(int period_s, int stall_s, void (*status)(char *buf, unsigned size, unsigned *progress))
{
	if (hb_up)
		return;
	hb_period = period_s > 0 ? period_s : 10;
	hb_stall = stall_s > 0 ? stall_s : 30;
	hb_status = status;
	hb_stop = 0;
	if (!OSCreateThread(&hb_thread, hb_main, 0, NULL, hb_stack + sizeof(hb_stack), sizeof(hb_stack), 15,
			    OS_THREAD_ATTRIB_AFFINITY_CPU2))
		return;
	OSSetThreadName(&hb_thread, "kronos heartbeat");
	OSResumeThread(&hb_thread);
	hb_up = 1;
}

void log_wiiu_heartbeat_stop(void)
{
	int r;
	if (!hb_up)
		return;
	hb_stop = 1;
	OSJoinThread(&hb_thread, &r);
	hb_up = 0;
}
