/* gxcore owner (owner.h): the GPU owner thread, from Kronos's gxr_replay render thread (core 0), with an event-driven
 * idle instead of a 500 us poll. */
#include <stdlib.h>
#include <string.h>
#include "gxcore/clock.h"
#include "gxcore/log.h"
#include "gxcore/owner.h"
#if !defined(GXC_BACKEND_NONE)
#include "gxcore/device.h"
#endif
#ifdef GXC_WIIU
#include <malloc.h>
#include <coreinit/event.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
#endif

struct gxc_owner {
#ifdef GXC_WIIU
	OSThread thr;		/* first: OSThread wants 8-byte alignment (the struct is memalign'd) */
	OSEvent ev;
	uint8_t *stack;
#else
	pthread_t thr;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	int signaled;
#endif
	gxc_owner_desc d;
	int start_done, start_ok, frozen, quiesced, stop, done;
	gxc_owner_stats st;
};

/* ---- sleeping and waking ---- */
static int wait_signal(gxc_owner *o, uint32_t us)
{
#ifdef GXC_WIIU
	return OSWaitEventWithTimeout(&o->ev, (OSTime)us * 1000) ? 1 : 0;	/* timeout in ns */
#else
	struct timespec ts;
	int got;
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_nsec += (long)(us % 1000000) * 1000;
	ts.tv_sec += us / 1000000 + ts.tv_nsec / 1000000000;
	ts.tv_nsec %= 1000000000;
	pthread_mutex_lock(&o->mu);
	while (!o->signaled)
		if (pthread_cond_timedwait(&o->cv, &o->mu, &ts) == ETIMEDOUT)
			break;
	got = o->signaled;
	o->signaled = 0;
	pthread_mutex_unlock(&o->mu);
	return got;
#endif
}

void gxc_owner_wake(gxc_owner *o)
{
	if (!o)
		return;
#ifdef GXC_WIIU
	OSSignalEvent(&o->ev);
#else
	pthread_mutex_lock(&o->mu);
	o->signaled = 1;
	pthread_cond_signal(&o->cv);
	pthread_mutex_unlock(&o->mu);
#endif
}

static void notify(void *arg)
{
	gxc_owner_wake((gxc_owner *)arg);
}

static int flag(int *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void set_flag(int *p, int v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

/* ---- the loop ---- */
static void owner_loop(gxc_owner *o)
{
	const gxc_owner_desc *d = &o->d;
	int ok = d->on_start ? d->on_start(d->user) : 1;
	o->start_ok = ok;
	set_flag(&o->start_done, 1);
	if (!ok) {
		set_flag(&o->done, 1);
		return;
	}
	if (d->ring)
		gxc_spsc_set_notify(d->ring, notify, o);
	while (!flag(&o->stop)) {
		const gxc_spsc_hdr *e;
		if (flag(&o->frozen)) {	/* the app is leaving: no GPU work, but first let the GPU finish */
			if (!o->quiesced) {
				if (d->on_quiesce)
					d->on_quiesce(d->user);
#if !defined(GXC_BACKEND_NONE)
				else
					gxc_device_quiesce();
#endif
				set_flag(&o->quiesced, 1);
			}
			wait_signal(o, d->idle_wait_us);
			continue;
		}
		e = d->ring ? gxc_spsc_peek(d->ring) : NULL;
		if (e) {
			uint64_t t0 = gxc_now_us();
			if (d->on_event)
				d->on_event(d->user, e);
			gxc_spsc_release(d->ring, e);
			o->st.events++;
			o->st.busy_us += gxc_now_us() - t0;
			continue;
		}
		if (d->on_idle)
			d->on_idle(d->user);
		if (d->ring) {	/* say we sleep, then look again: a commit after this point will wake us */
			gxc_spsc_consumer_waiting(d->ring, 1);
			if (gxc_spsc_peek(d->ring)) {
				gxc_spsc_consumer_waiting(d->ring, 0);
				continue;
			}
		}
		o->st.sleeps++;
		if (wait_signal(o, d->idle_wait_us))
			o->st.wakes++;
		if (d->ring)
			gxc_spsc_consumer_waiting(d->ring, 0);
	}
	if (d->on_stop)
		d->on_stop(d->user);
#if !defined(GXC_BACKEND_NONE)
	else
		gxc_device_shutdown();
#endif
	set_flag(&o->done, 1);
}

#ifdef GXC_WIIU
static int thread_main(int argc, const char **argv)
{
	(void)argc;
	owner_loop((gxc_owner *)(void *)argv);
	return 0;
}
#else
static void *thread_main(void *arg)
{
	owner_loop((gxc_owner *)arg);
	return NULL;
}
#endif

gxc_owner *gxc_owner_start(const gxc_owner_desc *d)
{
	gxc_owner *o;
	uint32_t stack = d->stack_bytes ? d->stack_bytes : 256u << 10;
	int i;
#ifdef GXC_WIIU
	OSThreadAttributes aff = d->core == 0 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : d->core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1 :
				 d->core == 2 ? OS_THREAD_ATTRIB_AFFINITY_CPU2 : OS_THREAD_ATTRIB_AFFINITY_ANY;
	o = (gxc_owner *)memalign(16, sizeof(*o));
	if (!o)
		return NULL;
	memset(o, 0, sizeof(*o));
	o->d = *d;
	if (!o->d.idle_wait_us)
		o->d.idle_wait_us = 2000;
	OSInitEvent(&o->ev, FALSE, OS_EVENT_MODE_AUTO);
	o->stack = (uint8_t *)memalign(16, stack);
	if (!o->stack || !OSCreateThread(&o->thr, thread_main, 0, (char *)o, o->stack + stack, stack,
					 d->priority ? d->priority : 16, aff)) {
		gxc_log("gxc owner: cannot create thread %s", d->name ? d->name : "");
		free(o->stack);
		free(o);
		return NULL;
	}
	if (d->name)
		OSSetThreadName(&o->thr, d->name);
	OSResumeThread(&o->thr);
#else
	pthread_attr_t at;
	o = (gxc_owner *)calloc(1, sizeof(*o));
	if (!o)
		return NULL;
	o->d = *d;
	if (!o->d.idle_wait_us)
		o->d.idle_wait_us = 2000;
	pthread_mutex_init(&o->mu, NULL);
	pthread_cond_init(&o->cv, NULL);
	pthread_attr_init(&at);
	pthread_attr_setstacksize(&at, stack < (64u << 10) ? (64u << 10) : stack);
	if (pthread_create(&o->thr, &at, thread_main, o)) {
		pthread_attr_destroy(&at);
		free(o);
		return NULL;
	}
	pthread_attr_destroy(&at);
#endif
	for (i = 0; i < 20000 && !flag(&o->start_done); i++)
		gxc_sleep_us(500);
	if (!flag(&o->start_done) || !o->start_ok) {
		gxc_log("gxc owner: %s did not start (%s)", d->name ? d->name : "", flag(&o->start_done) ? "on_start failed" : "timeout");
		return NULL;	/* the thread (if any) ends by itself; its memory goes with the process */
	}
	return o;
}

int gxc_owner_freeze(gxc_owner *o, uint32_t wait_ms)
{
	uint32_t i;
	if (!o)
		return 1;
	set_flag(&o->frozen, 1);
	gxc_owner_wake(o);
	for (i = 0; i < wait_ms && !flag(&o->quiesced) && !flag(&o->done); i++)
		gxc_sleep_us(1000);
	return flag(&o->quiesced) || flag(&o->done);
}

int gxc_owner_stop(gxc_owner *o, uint32_t wait_ms)
{
	uint32_t i;
	if (!o)
		return 1;
	set_flag(&o->stop, 1);
	gxc_owner_wake(o);
	for (i = 0; i < wait_ms && !flag(&o->done); i++)
		gxc_sleep_us(1000);
	if (!flag(&o->done))
		return 0;	/* never joined: a stuck GPU thread must not keep the app from leaving */
#ifndef GXC_WIIU
	pthread_join(o->thr, NULL);
	pthread_mutex_destroy(&o->mu);
	pthread_cond_destroy(&o->cv);
	free(o);
#endif
	/* Wii U: the thread object and stack go with the process (freeing them under a just-finished thread is not worth
	   the risk at exit) */
	return 1;
}

gxc_owner_stats gxc_owner_stats_get(const gxc_owner *o)
{
	return o->st;
}

int gxc_owner_is_current(const gxc_owner *o)
{
#ifdef GXC_WIIU
	return OSGetCurrentThread() == &o->thr;
#else
	return pthread_equal(pthread_self(), o->thr);
#endif
}
