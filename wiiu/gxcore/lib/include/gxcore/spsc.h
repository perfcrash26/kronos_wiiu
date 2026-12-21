/* gxcore spsc: a single-producer / single-consumer ring of variable-size events (8-byte header + payload, 4-byte
 * aligned). From Kronos's vdp_rec ring (core 1 records, core 0 replays); the event types belong to the guest.
 *
 * Contract:
 * - one producer thread (begin / commit / put) and one consumer thread (peek / release); either may be any core.
 * - an event never wraps: when it does not fit before the end of the buffer, a GXC_SPSC_WRAP header (or nothing, if
 *   fewer than 8 bytes are left) sends the consumer back to the start. Type 0 is reserved for that.
 * - when the ring is full the producer waits (counted in full_waits); the stall hook is called about every 2 s of a wait.
 * - commit publishes with release order; peek reads with acquire order: payload bytes written before commit are seen.
 * - the notify hook (owner.h wires it) runs on the producer after a commit only when the consumer said it is asleep. */
#ifndef GXCORE_SPSC_H
#define GXCORE_SPSC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define GXC_SPSC_WRAP 0

typedef struct gxc_spsc_hdr {
	uint16_t type;		/* guest event type, 1..65535 */
	uint16_t arg;
	uint32_t size;		/* payload bytes (a multiple of 4), header not included */
} gxc_spsc_hdr;

typedef struct gxc_spsc_stats {
	uint64_t events, bytes;		/* since init, headers and wrap padding included in bytes */
	uint32_t high_water;		/* most bytes in the ring at a commit */
	uint32_t full_waits;		/* begins that had to wait for space */
	uint64_t wait_us;		/* time spent waiting for space */
	uint64_t notifies;		/* notify hook calls */
} gxc_spsc_stats;

/* the fields are private: use the functions */
typedef struct gxc_spsc {
	uint8_t *buf;
	uint32_t size, mask;
	uint32_t head;			/* producer position (monotonic, wraps at 2^32) */
	uint32_t pub_head;		/* published head */
	uint32_t tail;			/* consumer position, published */
	uint32_t cur_total, cur_off;
	int consumer_waiting;
	void (*notify)(void *arg);
	void *notify_arg;
	void (*stall)(double waited_s, void *arg);
	void *stall_arg;
	gxc_spsc_stats st;
} gxc_spsc;

/* mem: bytes (a power of two, >= 64) owned by the caller for the ring's life. 0 on bad arguments. */
int gxc_spsc_init(gxc_spsc *r, void *mem, uint32_t bytes);

/* producer */
void *gxc_spsc_begin(gxc_spsc *r, uint16_t type, uint16_t arg, uint32_t size);	/* NULL: type 0 or size > bytes / 2 */
void gxc_spsc_commit(gxc_spsc *r);			/* publishes the event begun last */
int gxc_spsc_put(gxc_spsc *r, uint16_t type, uint16_t arg, const void *data, uint32_t size);	/* begin + copy + commit */
uint32_t gxc_spsc_used(gxc_spsc *r);			/* bytes in the ring (either side; a snapshot) */
void gxc_spsc_set_stall_hook(gxc_spsc *r, void (*fn)(double waited_s, void *arg), void *arg);

/* consumer */
const gxc_spsc_hdr *gxc_spsc_peek(gxc_spsc *r);	/* the next event or NULL (empty); valid until release */
void gxc_spsc_release(gxc_spsc *r, const gxc_spsc_hdr *e);
static inline const void *gxc_spsc_payload(const gxc_spsc_hdr *e) { return e + 1; }

/* wake-up protocol (owner.h): the consumer sets waiting = 1, peeks again, then sleeps; the producer calls notify after
 * a commit that sees waiting = 1 (sequentially consistent on both sides: no lost wake-up) */
void gxc_spsc_set_notify(gxc_spsc *r, void (*fn)(void *arg), void *arg);
void gxc_spsc_consumer_waiting(gxc_spsc *r, int waiting);

const gxc_spsc_stats *gxc_spsc_stats_get(const gxc_spsc *r);	/* producer-side counters */

#ifdef __cplusplus
}
#endif
#endif
