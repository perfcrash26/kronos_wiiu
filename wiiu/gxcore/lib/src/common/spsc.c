/* gxcore spsc (spsc.h), from Kronos's vdp_rec ring. */
#include <string.h>
#include "gxcore/clock.h"
#include "gxcore/spsc.h"

int gxc_spsc_init(gxc_spsc *r, void *mem, uint32_t bytes)
{
	if (!r || !mem || bytes < 64 || (bytes & (bytes - 1)))
		return 0;
	memset(r, 0, sizeof(*r));
	r->buf = (uint8_t *)mem;
	r->size = bytes;
	r->mask = bytes - 1;
	return 1;
}

uint32_t gxc_spsc_used(gxc_spsc *r)
{
	return __atomic_load_n(&r->pub_head, __ATOMIC_ACQUIRE) - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
}

static uint32_t free_bytes(gxc_spsc *r)
{
	return r->size - (r->head - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE));
}

static void publish(gxc_spsc *r)
{
	__atomic_store_n(&r->pub_head, r->head, __ATOMIC_RELEASE);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	if (r->notify && __atomic_load_n(&r->consumer_waiting, __ATOMIC_SEQ_CST)) {
		r->st.notifies++;
		r->notify(r->notify_arg);
	}
}

/* waits until need bytes are free after head */
static void wait_space(gxc_spsc *r, uint32_t need)
{
	uint64_t t0, next;
	if (free_bytes(r) >= need)
		return;
	t0 = gxc_now_us();
	next = t0 + 2000000;
	r->st.full_waits++;
	publish(r);	/* what is written so far must be visible, or the consumer could wait for us */
	while (free_bytes(r) < need) {
		gxc_sleep_us(50);
		if (r->stall && gxc_now_us() > next) {
			r->stall((double)(gxc_now_us() - t0) / 1e6, r->stall_arg);
			next = gxc_now_us() + 2000000;
		}
	}
	r->st.wait_us += gxc_now_us() - t0;
}

void *gxc_spsc_begin(gxc_spsc *r, uint16_t type, uint16_t arg, uint32_t size)
{
	uint32_t total = 8 + ((size + 3) & ~3u), off;
	gxc_spsc_hdr *h;
	if (!r->buf || type == GXC_SPSC_WRAP || total > r->size / 2)
		return NULL;
	off = r->head & r->mask;
	if (off + total > r->size) {	/* never split an event: skip the rest of the buffer */
		uint32_t pad = r->size - off;
		wait_space(r, pad);
		if (pad >= 8) {
			h = (gxc_spsc_hdr *)(r->buf + off);
			h->type = GXC_SPSC_WRAP;
			h->arg = 0;
			h->size = pad - 8;
		}
		r->head += pad;
		r->st.bytes += pad;
		off = 0;
	}
	wait_space(r, total);
	h = (gxc_spsc_hdr *)(r->buf + off);
	h->type = type;
	h->arg = arg;
	h->size = (size + 3) & ~3u;
	r->cur_off = off;
	r->cur_total = total;
	return h + 1;
}

void gxc_spsc_commit(gxc_spsc *r)
{
	uint32_t used;
	r->head += r->cur_total;
	r->st.events++;
	r->st.bytes += r->cur_total;
	used = r->head - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
	if (used > r->st.high_water)
		r->st.high_water = used;
	publish(r);
}

int gxc_spsc_put(gxc_spsc *r, uint16_t type, uint16_t arg, const void *data, uint32_t size)
{
	void *p = gxc_spsc_begin(r, type, arg, size);
	if (!p)
		return 0;
	if (size)
		memcpy(p, data, size);
	gxc_spsc_commit(r);
	return 1;
}

const gxc_spsc_hdr *gxc_spsc_peek(gxc_spsc *r)
{
	for (;;) {
		uint32_t t = r->tail, h = __atomic_load_n(&r->pub_head, __ATOMIC_ACQUIRE), off;
		const gxc_spsc_hdr *e;
		if (t == h)
			return NULL;
		off = t & r->mask;
		if (r->size - off < 8) {
			__atomic_store_n(&r->tail, t + (r->size - off), __ATOMIC_RELEASE);
			continue;
		}
		e = (const gxc_spsc_hdr *)(r->buf + off);
		if (e->type == GXC_SPSC_WRAP) {
			__atomic_store_n(&r->tail, t + (r->size - off), __ATOMIC_RELEASE);
			continue;
		}
		return e;
	}
}

void gxc_spsc_release(gxc_spsc *r, const gxc_spsc_hdr *e)
{
	__atomic_store_n(&r->tail, r->tail + 8 + e->size, __ATOMIC_RELEASE);
}

void gxc_spsc_set_stall_hook(gxc_spsc *r, void (*fn)(double, void *), void *arg)
{
	r->stall = fn;
	r->stall_arg = arg;
}

void gxc_spsc_set_notify(gxc_spsc *r, void (*fn)(void *), void *arg)
{
	r->notify_arg = arg;
	__atomic_store_n(&r->notify, fn, __ATOMIC_RELEASE);
}

void gxc_spsc_consumer_waiting(gxc_spsc *r, int waiting)
{
	__atomic_store_n(&r->consumer_waiting, waiting, __ATOMIC_SEQ_CST);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

const gxc_spsc_stats *gxc_spsc_stats_get(const gxc_spsc *r)
{
	return &r->st;
}
