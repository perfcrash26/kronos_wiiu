/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu Wii U main (krppcu.wuhb, H7): the same cases with generated code running natively in the codegen area
 * (krppc_host_wiiu.c), not in the simulator. The cases run on a thread on the codegen core (generated code may be
 * written and run there only), below the app thread's priority so the app thread still serves ProcUI during a case.
 *
 * Output (krppcu 3): a line is copied into a ring under a mutex held for the copy only; the thread that logs makes no
 * OS call for it (no console, file or socket call, no wait). Two threads drain the ring:
 *   sd   (core 0, not the codegen core): OSConsoleWrite and sd:/wiiu/krppcu/results.txt (the primary log: every line);
 *        fflush + fsync (FSAFlushFile) after each batch, the file closed and reopened ("a") after each case result,
 *        heartbeat, stall or crash line, so a power-off mid-run keeps the lines; also the heartbeat, the watchdog and
 *        crash reports
 *   udp  (the app thread's core, as in console run 2): UDP broadcast port 4405 "[krppcu +s.ms #n] line"; a failed
 *        send reopens the socket (the connection too, when the address is gone)
 * A full ring drops a reader's oldest line (counted: sd_drop, udp_drop), never blocks the writer.
 * Heartbeat every 10 s of a case: "krppcu: alive case= s= progress=i/n at=<position> udp_sent= udp_err= udp_drop=
 * reopen= errno= sd_drop= sd_lag= udp_lag=". Watchdog: the test thread's progress (krppcu_progress and its position)
 * not moving for 30 s: "krppcu: stall case= s= last_progress=<position> n=<count> idle=<s> ..." (again every 30 s);
 * the udp thread stuck with lines to send: "krppcu: stall thread=udp ..." (from the sd thread); the sd thread stuck:
 * "krppcu: stall thread=sd ..." (from the udp thread: UDP only). A DSI / ISI / program exception on any thread parks
 * that thread (instead of the OS halting the app); the sd thread writes "krppcu: CRASH type= thread= srr0= lr= dar=
 * dsisr= ins= at=<position>" and, if it was the test thread, the run ends with a failed summary.
 * Console run 2 stopped right after U1c's first cov line with every thread silent: the test thread held the one log
 * mutex across OSConsoleWrite and the SD write + fflush, and the log thread took that mutex for every send and every
 * heartbeat, so one blocked call in that section stopped all output (README "Console").
 * Optional files in sd:/wiiu/krppcu/:
 *   cases.txt  case ids (commas, spaces or lines; # comments): run these, in this order (no rebuild)
 *   opts.txt   one key a line: "cases=U1a,H4a" (cases.txt wins), "seeds=<n>", "scale=<n>" (either: every case at
 *              those sizes, the profile off), "profile=0|1", "selftest=stall|crash" (checks the diagnostics before
 *              the cases: 40 s without progress, or a store to address 0), "f5=0|1" (F5 for every case, default 1),
 *              "f4l=0|1" (as x86 -k f4l=), "scudsp=0|1" (the SCU DSP fast run for every case, default 1)
 * Default: the console profile (krppcu_run.c). Cases that need the x86 side (binutils) report skip with the reason.
 * At the end: the summary, a 30 s hold (summary every 5 s), SYSLaunchMenu, "krppcu: exit". */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <coreinit/codegen.h>
#include <coreinit/context.h>
#include <coreinit/core.h>
#include <coreinit/debug.h>
#include <coreinit/exception.h>
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <nn/ac.h>
#include <sysapp/launch.h>
#include <whb/proc.h>
#include "krppcu.h"
#include "codegen_wiiu.h"

extern int kr_scu_dsp;	/* krfast.h: the SCU DSP fast run (opts.txt scudsp=0|1; default 1) */

#ifndef KRPPCU_BUILD
#define KRPPCU_BUILD "dev"
#endif
/* seeds per case on the console, for the cases the profile does not cut */
#ifndef KRPPCU_WIIU_SEEDS
#define KRPPCU_WIIU_SEEDS 2
#endif

#define SD_DIR "fs:/vol/external01/wiiu/krppcu/"
#define SD_FILE SD_DIR "results.txt"
#define LOG_PORT 4405
#define HEARTBEAT_MS 10000
#define STALL_MS 30000
#define MS(x) OSMillisecondsToTicks(x)
#define ELAPSED_MS(t) ((uint64_t)OSTicksToMilliseconds(OSGetSystemTime() - (t)))

static OSTime t_start;
static char summary[256];

/* ---- the ring: out() copies a line in (the mutex held for the copy only); the sd and udp threads copy out ---- */
#define RN 1024
#define LMAX 600
struct rline {
	uint32_t ms, seq;
	uint16_t len;
	char s[LMAX];
};
static OSMutex mtx;	/* the ring and its cursors, the case state, summary */
static struct rline ring[RN];
static unsigned r_tail, r_sd, r_udp, seq;
static unsigned sd_drop, udp_drop;

static void out(const char *line)
{
	const uint32_t ms = (uint32_t)ELAPSED_MS(t_start);
	size_t n = strlen(line);
	struct rline *l;
	if (n > LMAX)
		n = LMAX;
	OSLockMutex(&mtx);
	if (r_tail - r_sd >= RN) {	/* a stuck reader loses its oldest line, the writer never waits */
		r_sd++;
		sd_drop++;
	}
	if (r_tail - r_udp >= RN) {
		r_udp++;
		udp_drop++;
	}
	l = &ring[r_tail % RN];
	l->ms = ms;
	l->seq = seq++;
	l->len = (uint16_t)n;
	memcpy(l->s, line, n);
	r_tail++;
	if (!strncmp(line, "KRPPCU summary", 14))
		snprintf(summary, sizeof(summary), "%s", line);
	OSUnlockMutex(&mtx);
}

/* the next line for a reader (*cur: r_sd or r_udp), copied out; 0: none */
static int take(unsigned *cur, struct rline *to)
{
	int got = 0;
	OSLockMutex(&mtx);
	if (*cur != r_tail) {
		memcpy(to, &ring[*cur % RN], sizeof(*to));
		(*cur)++;
		got = 1;
	}
	OSUnlockMutex(&mtx);
	return got;
}

static unsigned lag(const unsigned *cur)
{
	unsigned n;
	OSLockMutex(&mtx);
	n = r_tail - *cur;
	OSUnlockMutex(&mtx);
	return n;
}

/* the frontends' log call (log_wiiu.h), for codegen_wiiu.c: its lines as "krppcu: ..." lines */
void blog(const char *fmt, ...)
{
	char l[600];
	va_list ap;
	int n = snprintf(l, sizeof(l), "krppcu: ");
	va_start(ap, fmt);
	vsnprintf(l + n, sizeof(l) - n, fmt, ap);
	va_end(ap);
	out(l);
}

/* ---- the running case (set by the test thread, read by the sd thread) ---- */
static int case_on;
static OSTime case_t0;
static char case_id[16];
static volatile int done, test_running;

/* ---- crashes: an exception callback records and parks the thread (no locks, no calls); the sd thread reports ---- */
static OSThread test_thread, sd_thread, udp_thread;
static volatile uint32_t crash_n, crash_type, crash_srr0, crash_lr, crash_dar, crash_dsisr, crash_ins;
static OSThread *volatile crash_thread;
static volatile int test_crashed;

static void park(void)
{
	for (;;)
		OSSleepTicks(MS(1000));
}

static BOOL crash_record(uint32_t type, OSContext *ctx)
{
	if (!crash_n) {	/* the first one is kept */
		crash_type = type;
		crash_srr0 = ctx->srr0;
		crash_lr = ctx->lr;
		crash_dar = ctx->dar;
		crash_dsisr = ctx->dsisr;
		crash_ins = ctx->srr0 >= 0x01000000u && ctx->srr0 < 0x10000000u && !(ctx->srr0 & 3)
				    ? *(const uint32_t *)(uintptr_t)ctx->srr0 : 0;
		crash_thread = OSGetCurrentThread();
		if (crash_thread == &test_thread)
			test_crashed = 1;
	}
	crash_n++;
	ctx->srr0 = (uint32_t)(uintptr_t)&park;
	return TRUE;
}
static BOOL on_dsi(OSContext *c) { return crash_record(2, c); }
static BOOL on_isi(OSContext *c) { return crash_record(3, c); }
static BOOL on_program(OSContext *c) { return crash_record(6, c); }

static const char *thread_name(OSThread *t)
{
	return t == &test_thread ? "tests" : t == &sd_thread ? "sd" : t == &udp_thread ? "udp" : "other";
}

/* the test thread's position, spaces as _ (it writes it while we read: a torn copy is still a clue) */
static void where(char *at, size_t n)
{
	unsigned i;
	snprintf(at, n, "%s", krppcu_where);
	for (i = 0; at[i]; i++)
		if (at[i] == ' ')
			at[i] = '_';
}

/* ---- UDP (the udp thread only) ---- */
static int sock = -1;
static unsigned udp_sent, udp_err, udp_reopen;
static int udp_errno;
static volatile unsigned udp_beat, sd_beat;	/* loop counters: each thread watches the other's */
static volatile int sd_stop, udp_stop;

/* a new socket; the connection brought up again when the address is gone (may block) */
static void udp_open(void)
{
	uint32_t ip = 0;
	if (sock >= 0)
		close(sock);
	if (NNResult_IsFailure(ACGetAssignedAddress(&ip)) || !ip)
		ACConnect();
	sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (sock >= 0) {
		int one = 1;
		setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	}
}

static int udp_try(const char *pkt, int n)
{
	struct sockaddr_in a;
	if (sock < 0)
		return 0;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(LOG_PORT);
	a.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	return sendto(sock, pkt, n, 0, (struct sockaddr *)&a, sizeof(a)) == n;
}

/* send; on an error: reopen and send once more, else drop it (the SD log keeps every line) */
static void udp_send(const char *pkt, int n)
{
	char l[160];
	if (udp_try(pkt, n)) {
		udp_sent++;
		return;
	}
	udp_err++;
	udp_errno = sock >= 0 ? errno : -1;
	udp_reopen++;
	udp_open();
	if (udp_try(pkt, n))
		udp_sent++;
	else {
		OSLockMutex(&mtx);
		udp_drop++;
		OSUnlockMutex(&mtx);
		OSSleepTicks(MS(500));	/* the network is down: try again at the next line, not in a tight loop */
	}
	if (udp_err <= 5 || udp_err % 100 == 0) {
		snprintf(l, sizeof(l), "krppcu: udp send failed errno=%d errors=%u: socket reopened (%s)", udp_errno, udp_err,
			 sock >= 0 ? "ok" : "no socket");
		out(l);
	}
}

static int udp_main(int argc, const char **argv)
{
	static struct rline l;
	static char pkt[LMAX + 48];
	unsigned sd_seen = 0;
	OSTime sd_t = OSGetSystemTime(), sd_said = 0;
	(void)argc;
	(void)argv;
	udp_open();
	for (;;) {
		udp_beat++;
		if (take(&r_udp, &l)) {
			int n = snprintf(pkt, sizeof(pkt), "[krppcu +%u.%03u #%u] %.*s\n", (unsigned)(l.ms / 1000),
					 (unsigned)(l.ms % 1000), (unsigned)l.seq, (int)l.len, l.s);
			if (n > (int)sizeof(pkt) - 1)
				n = sizeof(pkt) - 1;
			udp_send(pkt, n);
			OSSleepTicks(MS(2));	/* pace: bursts were dropped by the receiver */
			continue;
		}
		/* the sd thread's loop not turning for 30 s (it ends first, at the exit) */
		if (sd_beat != sd_seen || sd_stop) {
			sd_seen = sd_beat;
			sd_t = OSGetSystemTime();
			sd_said = 0;
		} else if (ELAPSED_MS(sd_t) >= STALL_MS && (!sd_said || ELAPSED_MS(sd_said) >= STALL_MS)) {
			char m[160];
			sd_said = OSGetSystemTime();
			snprintf(m, sizeof(m), "krppcu: stall thread=sd idle=%u sd_lag=%u", (unsigned)(ELAPSED_MS(sd_t) / 1000),
				 lag(&r_sd));
			out(m);
		}
		if (udp_stop)
			break;
		OSSleepTicks(MS(20));
	}
	if (sock >= 0)
		close(sock);
	sock = -1;
	return 0;
}

/* ---- the SD log: the sd thread only (main opens it before the thread starts and closes it after it ends) ---- */
static FILE *results;
static unsigned sd_reopen_fail;

/* the lines on the card: fflush, then fsync (FSAFlushFile); reopen: also close and open "a" (the directory entry) */
static void sd_commit(int reopen)
{
	if (!results) {	/* a reopen that failed: try again */
		if ((results = fopen(SD_FILE, "a")) == NULL)
			sd_reopen_fail++;
		return;
	}
	fflush(results);
	fsync(fileno(results));
	if (reopen) {
		fclose(results);
		if ((results = fopen(SD_FILE, "a")) == NULL)
			sd_reopen_fail++;
	}
}

static void heartbeat(void)
{
	static OSTime last;
	char l[480], at[160], id[16];
	int on;
	OSTime t0;
	OSLockMutex(&mtx);
	on = case_on;
	t0 = case_t0;
	memcpy(id, case_id, sizeof(id));
	OSUnlockMutex(&mtx);
	if (!on)
		return;
	if (last < t0)
		last = t0;
	if (ELAPSED_MS(last) < HEARTBEAT_MS)
		return;
	last = OSGetSystemTime();
	where(at, sizeof(at));
	snprintf(l, sizeof(l), "krppcu: alive case=%s s=%u progress=%u/%u at=%s udp_sent=%u udp_err=%u udp_drop=%u "
		 "reopen=%u errno=%d sd_drop=%u sd_lag=%u udp_lag=%u", id, (unsigned)(ELAPSED_MS(t0) / 1000), krppcu_case_i,
		 krppcu_case_n, at, udp_sent, udp_err, udp_drop, udp_reopen, udp_errno, sd_drop, lag(&r_sd), lag(&r_udp));
	out(l);
}

/* the test thread not moving for 30 s (its counter and its position); the udp thread stuck with lines to send */
static void watchdog(void)
{
	static unsigned seen_n, seen_hash, udp_seen;
	static OSTime moved, said, udp_t, udp_said;
	char l[480], at[160], id[16];
	unsigned h = 2166136261u, i;
	const unsigned n = krppcu_progress;
	OSTime t0;
	if (!moved)
		moved = udp_t = OSGetSystemTime();
	where(at, sizeof(at));
	for (i = 0; at[i]; i++)
		h = (h ^ (unsigned char)at[i]) * 16777619u;
	if (!test_running || n != seen_n || h != seen_hash) {
		seen_n = n;
		seen_hash = h;
		moved = OSGetSystemTime();
		said = 0;
	} else if (ELAPSED_MS(moved) >= STALL_MS && (!said || ELAPSED_MS(said) >= STALL_MS)) {
		said = OSGetSystemTime();
		OSLockMutex(&mtx);
		t0 = case_on ? case_t0 : 0;
		snprintf(id, sizeof(id), "%s", case_on ? case_id : "-");
		OSUnlockMutex(&mtx);
		snprintf(l, sizeof(l), "krppcu: stall case=%s s=%u last_progress=%s n=%u idle=%u progress=%u/%u udp_lag=%u "
			 "udp_sent=%u", id, t0 ? (unsigned)(ELAPSED_MS(t0) / 1000) : 0, at, n, (unsigned)(ELAPSED_MS(moved) / 1000),
			 krppcu_case_i, krppcu_case_n, lag(&r_udp), udp_sent);
		out(l);
	}
	if (udp_beat != udp_seen || !lag(&r_udp)) {
		udp_seen = udp_beat;
		udp_t = OSGetSystemTime();
		udp_said = 0;
	} else if (ELAPSED_MS(udp_t) >= STALL_MS && (!udp_said || ELAPSED_MS(udp_said) >= STALL_MS)) {
		udp_said = OSGetSystemTime();
		snprintf(l, sizeof(l), "krppcu: stall thread=udp idle=%u udp_lag=%u udp_sent=%u udp_err=%u",
			 (unsigned)(ELAPSED_MS(udp_t) / 1000), lag(&r_udp), udp_sent, udp_err);
		out(l);
	}
}

static void crash_report(void)
{
	static uint32_t told;
	char l[320], at[160];
	const uint32_t n = crash_n;
	if (!n || n == told)
		return;
	if (!told) {
		const uint32_t t = crash_type;
		where(at, sizeof(at));
		snprintf(l, sizeof(l), "krppcu: CRASH type=%s thread=%s srr0=%08x lr=%08x dar=%08x dsisr=%08x ins=%08x at=%s",
			 t == 2 ? "dsi" : t == 3 ? "isi" : "program", thread_name(crash_thread), (unsigned)crash_srr0,
			 (unsigned)crash_lr, (unsigned)crash_dar, (unsigned)crash_dsisr, (unsigned)crash_ins, at);
		out(l);
	}
	if (n > 1) {
		snprintf(l, sizeof(l), "krppcu: CRASH count=%u (the first one above)", (unsigned)n);
		out(l);
	}
	told = n;
}

static int sd_main(int argc, const char **argv)
{
	static struct rline l;
	static char con[LMAX + 48];
	(void)argc;
	(void)argv;
	for (;;) {
		int wrote = 0, reopen = 0, n;
		sd_beat++;
		crash_report();
		heartbeat();
		watchdog();
		while (take(&r_sd, &l)) {
			n = snprintf(con, sizeof(con), "[krppcu +%u.%03u #%u] %.*s\n", (unsigned)(l.ms / 1000),
				     (unsigned)(l.ms % 1000), (unsigned)l.seq, (int)l.len, l.s);
			if (n > (int)sizeof(con) - 1)
				n = sizeof(con) - 1;
			OSConsoleWrite(con, (uint32_t)n);
			if (results) {
				fwrite(l.s, 1, l.len, results);
				fputc('\n', results);
			}
			wrote = 1;
			/* closed and reopened after a case result, a heartbeat, a stall or a crash line */
			if (!strncmp(l.s, "KRPPCU ", 7) || !strncmp(l.s, "krppcu: alive ", 14) ||
			    !strncmp(l.s, "krppcu: stall ", 14) || !strncmp(l.s, "krppcu: CRASH ", 14))
				reopen = 1;
		}
		if (wrote)
			sd_commit(reopen);
		if (sd_stop && !lag(&r_sd))
			break;
		OSSleepTicks(MS(50));
	}
	return 0;
}

static void case_start(const char *id)
{
	char l[96];
	OSLockMutex(&mtx);
	case_t0 = OSGetSystemTime();
	snprintf(case_id, sizeof(case_id), "%s", id);
	case_on = 1;
	OSUnlockMutex(&mtx);
	snprintf(l, sizeof(l), "krppcu: run %s (%u/%u)", id, krppcu_case_i, krppcu_case_n);
	out(l);
}

/* the runner's ms= is clock(): a second line with the wall time of each case */
static void sink(const char *line)
{
	out(line);
	if (!strncmp(line, "KRPPCU case=", 12)) {
		char l[96];
		OSLockMutex(&mtx);
		case_on = 0;
		OSUnlockMutex(&mtx);
		snprintf(l, sizeof(l), "krppcu: wall case=%s ms=%u", case_id, (unsigned)ELAPSED_MS(case_t0));
		out(l);
	}
}

/* ---- sd:/wiiu/krppcu/cases.txt and opts.txt ---- */
static char opt_cases[1024];
static int opt_selftest;	/* 1 stall, 2 crash */

static int read_cases(void)
{
	char l[256], *p, *tok;
	size_t n = 0;
	FILE *f = fopen(SD_DIR "cases.txt", "r");
	if (!f)
		return 0;
	opt_cases[0] = 0;
	while (fgets(l, sizeof(l), f)) {
		if ((p = strchr(l, '#')))
			*p = 0;
		for (tok = strtok(l, ", \t\r\n"); tok; tok = strtok(NULL, ", \t\r\n"))
			if (n + strlen(tok) + 2 < sizeof(opt_cases))
				n += (size_t)snprintf(opt_cases + n, sizeof(opt_cases) - n, "%s%s", n ? "," : "", tok);
	}
	fclose(f);
	return 1;
}

static void read_opts(void)
{
	char l[600];
	int profile = -1, sized = 0;
	FILE *f = fopen(SD_DIR "opts.txt", "r");
	if (f) {
		while (fgets(l, sizeof(l), f)) {
			l[strcspn(l, "\r\n")] = 0;
			if (!strncmp(l, "cases=", 6))
				snprintf(opt_cases, sizeof(opt_cases), "%.1000s", l + 6);
			else if (!strncmp(l, "seeds=", 6) && atoi(l + 6) > 0) {
				krppcu_seeds = (unsigned)atoi(l + 6);
				sized = 1;
			} else if (!strncmp(l, "scale=", 6) && atoi(l + 6) > 0) {
				krppcu_scale = (unsigned)atoi(l + 6);
				sized = 1;
			} else if (!strncmp(l, "profile=", 8))
				profile = atoi(l + 8) != 0;
			else if (!strncmp(l, "selftest=", 9))
				opt_selftest = !strcmp(l + 9, "stall") ? 1 : !strcmp(l + 9, "crash") ? 2 : 0;
			else if (!strncmp(l, "f5=", 3))
				krblk_revive = atoi(l + 3) != 0;	/* x86 -k f5= */
			else if (!strncmp(l, "f4l=", 4))
				krppcu_f4l = atoi(l + 4);	/* x86 -k f4l= */
			else if (!strncmp(l, "scudsp=", 7))
				kr_scu_dsp = atoi(l + 7) != 0;	/* x86 -k scudsp= */
		}
		fclose(f);
	}
	krppcu_profile = profile >= 0 ? profile : !sized;
}

/* ---- the test thread (the codegen core) ---- */
static int test_main(int argc, const char **argv)
{
	(void)argc;
	(void)argv;
	test_running = 1;
	codegen_wiiu_register();	/* krppc's code area (krppc_set_host), from this thread's core */
	if (opt_selftest == 1) {	/* the watchdog must report this */
		const OSTime t0 = OSGetSystemTime();
		snprintf(krppcu_where, sizeof(krppcu_where), "selftest stall");
		while (ELAPSED_MS(t0) < 40000)
			;
	} else if (opt_selftest == 2) {	/* the exception callback must park this thread */
		snprintf(krppcu_where, sizeof(krppcu_where), "selftest crash");
		volatile uint32_t *volatile p = NULL;
		*p = 1;	/* a DSI */
	}
	krppcu_run_all(opt_cases[0] ? opt_cases : NULL, 0, KRPPCU_BUILD);
	test_running = 0;
	__atomic_store_n(&done, 1, __ATOMIC_RELEASE);
	return 0;
}

static uint8_t test_stack[4u << 20] __attribute__((aligned(16)));
static uint8_t sd_stack[64u << 10] __attribute__((aligned(16)));
static uint8_t udp_stack[64u << 10] __attribute__((aligned(16)));

/* the network for the UDP lines: up to wait_ms for an address */
static void net_up(int wait_ms)
{
	uint32_t ip = 0;
	int ms;
	ACInitialize();
	ACConnect();
	for (ms = 0; ms < wait_ms && (NNResult_IsFailure(ACGetAssignedAddress(&ip)) || !ip); ms += 250)
		OSSleepTicks(MS(250));
}

static int start_thread(OSThread *t, int (*fn)(int, const char **), uint8_t *stack, uint32_t size, int prio, int core,
			const char *name)
{
	if (!OSCreateThread(t, fn, 0, NULL, stack + size, size, prio, (OSThreadAttributes)(1u << core)))
		return 0;
	OSSetThreadName(t, name);
	OSResumeThread(t);
	return 1;
}

int main(int argc, char **argv)
{
	char l[240];
	OSTime t0;
	unsigned k;
	int from_file, udp_ok, sd_ok;
	const int sd_core = OSGetCodegenCore() == 0 ? 2 : 0, udp_core = (int)OSGetCoreId();
	(void)argc;
	(void)argv;
	OSInitMutex(&mtx);
	t_start = OSGetSystemTime();
	WHBProcInit();
	OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, on_dsi);
	OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, on_isi);
	OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, on_program);
	mkdir("fs:/vol/external01/wiiu", 0777);
	mkdir(SD_DIR, 0777);
	results = fopen(SD_FILE, "w");
	/* the sd thread first (a core other than the codegen core): every line from here on reaches the card */
	sd_ok = start_thread(&sd_thread, sd_main, sd_stack, sizeof(sd_stack), 16, sd_core, "krppcu sd");
	net_up(15000);
	/* the udp thread: the app thread's core and priority (the tests run below it there) */
	udp_ok = start_thread(&udp_thread, udp_main, udp_stack, sizeof(udp_stack), 16, udp_core, "krppcu udp");
	krppcu_seeds = KRPPCU_WIIU_SEEDS;
	read_opts();
	from_file = read_cases();
	if (krppcu_f4l == 0 || krppcu_f4l == 1)
		krppcu_f4l_set(krppcu_f4l);
	krppcu_sink = sink;
	krppcu_case_start = case_start;
	snprintf(l, sizeof(l), "krppcu: start build=" KRPPCU_BUILD " (built " __DATE__ " " __TIME__ ") core=%u codegen_core=%u "
		 "udp_core=%d sd_core=%d f5=%d f4l=%d scudsp=%d%s", (unsigned)OSGetCoreId(), (unsigned)OSGetCodegenCore(),
		 udp_ok ? udp_core : -1, sd_ok ? sd_core : -1, krblk_revive, krppcu_f4l, kr_scu_dsp, results ? "" : " (no sd results.txt)");
	out(l);
	if (opt_cases[0]) {
		snprintf(l, sizeof(l), "krppcu: cases from %s: %.150s", from_file ? "cases.txt" : "opts.txt", opt_cases);
		out(l);
	}

	/* below the app thread (16): its ProcUI loop still runs during a long case */
	if (!start_thread(&test_thread, test_main, test_stack, sizeof(test_stack), 20, (int)OSGetCodegenCore(),
			  "krppcu tests")) {
		out("KRPPCU summary build=" KRPPCU_BUILD " cases=0 pass=0 fail=1 skip=0 result=fail note=no_test_thread");
	} else {
		while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE) && !test_crashed && WHBProcIsRunning())
			OSSleepTicks(MS(50));
		if (__atomic_load_n(&done, __ATOMIC_ACQUIRE))
			OSJoinThread(&test_thread, NULL);
		else if (test_crashed) {	/* parked: the summary says so */
			OSSleepTicks(MS(300));	/* the CRASH line first */
			snprintf(l, sizeof(l), "KRPPCU summary build=" KRPPCU_BUILD " cases=%u pass=0 fail=1 skip=0 result=fail "
				 "note=crash_in_case_%u", krppcu_case_n, krppcu_case_i);
			out(l);
		}
	}
	snprintf(l, sizeof(l), "krppcu: done udp_sent=%u udp_err=%u udp_drop=%u reopen=%u errno=%d sd_drop=%u "
		 "sd_reopen_fail=%u", udp_sent, udp_err, udp_drop, udp_reopen, udp_errno, sd_drop, sd_reopen_fail);
	out(l);

	/* hold 30 s so the UDP log gets out (the summary every 5 s), then leave through ProcUI */
	t0 = OSGetSystemTime();
	k = 0;
	while (WHBProcIsRunning() && ELAPSED_MS(t0) < 30000) {
		if (ELAPSED_MS(t0) >= k * 5000ull) {
			if (summary[0])
				out(summary);
			k++;
		}
		OSSleepTicks(MS(100));
	}
	out("krppcu: sd log closed");
	if (sd_ok) {	/* the sd thread drains the ring and ends; the file closed before the marker (a Cemu run ends there) */
		sd_stop = 1;
		OSJoinThread(&sd_thread, NULL);
	}
	if (results)
		fclose(results);
	results = NULL;
	out("krppcu: exit");	/* the run scripts' marker: Cemu goes no further than SYSLaunchMenu */
	OSConsoleWrite("[krppcu] krppcu: exit\n", 22);	/* (the sd thread wrote the console, and it has ended) */
	if (udp_ok) {	/* the rest out (up to 3 s), then the udp thread ends */
		for (t0 = OSGetSystemTime(); lag(&r_udp) && ELAPSED_MS(t0) < 3000;)
			OSSleepTicks(MS(20));
		udp_stop = 1;
		OSJoinThread(&udp_thread, NULL);
	}
	SYSLaunchMenu();
	while (WHBProcIsRunning())
		OSSleepTicks(MS(50));
	WHBProcShutdown();
	return 0;
}
