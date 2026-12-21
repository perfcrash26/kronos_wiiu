/* gxcore owner: the GPU owner thread. One thread owns GX2 (it calls gxc_device_init and every GX2 call after); it
 * consumes guest events from an spsc ring and sleeps on an event (not a poll) when the ring is empty. Leaving follows
 * the ProcUI order proven on the console by the Yabause / Kronos players:
 *   1. gxc_owner_freeze  (app thread, while the app still owns the foreground): the owner stops consuming and calls
 *      on_quiesce (default gxc_device_quiesce: the GPU finishes); no GX2 call after that.
 *   2. the app serves ProcUI until EXITING (ProcUIDrawDoneRelease on RELEASE_FOREGROUND).
 *   3. gxc_owner_stop    (app thread): the owner calls on_stop (default gxc_device_shutdown: WHBGfxShutdown only) and
 *      ends. Never a blocking join: stop waits up to wait_ms and reports.
 * Wii U: OSThread with core affinity; x86: pthread (core ignored). */
#ifndef GXCORE_OWNER_H
#define GXCORE_OWNER_H
#include <stdint.h>
#include "gxcore/spsc.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct gxc_owner gxc_owner;

typedef struct gxc_owner_desc {
	const char *name;		/* thread name */
	int core;			/* 0, 1, 2 (Wii U); -1 = any */
	uint32_t stack_bytes;		/* 0 = 256 KB; the run-time shader compiler (CafeGLSL) needs 4 MB */
	int priority;			/* Wii U 0 (highest) .. 31; 0 here = 16 */
	gxc_spsc *ring;			/* events in (producer = the app's thread); may be NULL (on_idle work only) */
	uint32_t idle_wait_us;		/* longest sleep while idle (also the latency of freeze / stop); 0 = 2000 */
	void *user;
	/* all callbacks run on the owner thread */
	int (*on_start)(void *user);			/* e.g. gxc_device_init; 0 = failed (the thread ends) */
	void (*on_event)(void *user, const gxc_spsc_hdr *e);	/* one event; released after the call */
	void (*on_idle)(void *user);			/* optional: ring empty, before sleeping */
	void (*on_quiesce)(void *user);		/* optional: default gxc_device_quiesce */
	void (*on_stop)(void *user);			/* optional: default gxc_device_shutdown */
} gxc_owner_desc;

/* starts the thread and waits for on_start. NULL on failure (thread not created or on_start returned 0). */
gxc_owner *gxc_owner_start(const gxc_owner_desc *d);
void gxc_owner_wake(gxc_owner *o);			/* any thread: end an idle sleep now */
/* app thread: stop consuming and quiesce; waits up to wait_ms for it. 1 = quiesced. */
int gxc_owner_freeze(gxc_owner *o, uint32_t wait_ms);
/* app thread, after ProcUI released the foreground: on_stop on the owner, then the thread ends. 1 = ended in time.
 * The descriptor memory is freed only when the thread ended. */
int gxc_owner_stop(gxc_owner *o, uint32_t wait_ms);

typedef struct gxc_owner_stats {
	uint64_t events, wakes, sleeps;		/* wakes = sleeps ended by a signal (not the timeout) */
	uint64_t busy_us;			/* time inside on_event */
} gxc_owner_stats;
gxc_owner_stats gxc_owner_stats_get(const gxc_owner *o);
int gxc_owner_is_current(const gxc_owner *o);		/* 1 on the owner thread */

#ifdef __cplusplus
}
#endif
#endif
