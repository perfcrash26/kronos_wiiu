/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: a log of everything that reaches the two SH-2s from outside (bench play=w:<file>), replayed by the unit suite
 * (wiiu/tests/krppc/krppcu_play.c) on the recompiler and on the interpreter with no emulator around them.
 *
 * CONTRACT
 *   Inside    an SH2Exec call is a slice: the SH-2, its on-chip devices and both Work RAMs run again in a replay and are
 *             not logged. All else is outside: what a device handler does (the bus lists of memory.c, every 64-KB page but
 *             Work RAM and BIOS, wrapped while recording), and what runs between two slices.
 *   Accesses  each access to such a page in a slice: CPU, size, address, value, the CPU's cycle count.
 *   Effects   what the outside changed, right after the access that did it or between two slices: bytes of Work RAM
 *             (the range of each SH2WriteNotify, and the span scheduler's store log), fields of either SH2_struct
 *             (krplay_fields, compared before and after) and the open rows, and interrupts (SH2Core->notifyInterrupt).
 *   Slices    budget, then at the end cycles, PC and a hash of the CPU's fields. A slice the scheduler cut (kr_cut) has the
 *             budget that ends it at the same instruction.
 *   Memory    a hash of both Work RAMs every krplay_hash_every slices and at the end: an outside write no notify told
 *             of shows there.
 *   Not       the cache emulation, code run from a device page, a state load while recording.
 *   Format    big-endian, the same bytes from x86 and the console: KRPLAY_MAGIC, the start state, records, KRPLAY_EOF.
 *   Off       krplay_on 0 (KR_MEASURE=0: the constant 0, no code). Emulation thread only. */
#ifndef KRPLAY_H
#define KRPLAY_H
#include <stdint.h>
#include <stddef.h>

struct SH2_struct_s;
#if defined(KR_MEASURE) && KR_MEASURE
extern int krplay_on;	/* 1 while recording */
void krplay_begin(struct SH2_struct_s *sh, uint32_t cycles);
void krplay_end(struct SH2_struct_s *sh);
void krplay_ram(uint32_t start, uint32_t length);
void krplay_irq(struct SH2_struct_s *sh);
void krplay_told(struct SH2_struct_s *sh);
void krplay_cut(struct SH2_struct_s *sh);
/* krsched.c: the running slice was cut (its target_cycles lowered) */
#define KRPLAY_CUT(sh) do { if (__builtin_expect(krplay_on, 0)) krplay_cut(sh); } while (0)
#else
#define krplay_on 0
#define KRPLAY_CUT(sh) ((void)0)
#endif

/* the format: a record is its tag byte (type, | cpu << 4, | log2(size) << 5 for accesses) and its fields */
#define KRPLAY_MAGIC 0x4B52504Cu	/* "KRPL", then u32 KRPLAY_VERSION, u32 krplay_layout(), u32 krplay_bios_hash()
					   (0: krplay_nobios, the ROM is neither read nor run) */
#define KRPLAY_VERSION 1u
enum {
	KRPLAY_EOF,
	KRPLAY_SLICE,	/* u32 budget */
	KRPLAY_STOP,	/* the slice's end: u32 cycles, u32 pc, u32 hash of the fields */
	KRPLAY_READ,	/* u32 address, u32 cycles, the value in its size */
	KRPLAY_WRITE,	/* the same */
	KRPLAY_MEM,	/* bytes of High (cpu 0) / Low (1) Work RAM: u32 offset, u32 length, the bytes */
	KRPLAY_STATE,	/* fields of the CPU: u8 count, count x (u8 field, u32 value) */
	KRPLAY_ROWS,	/* u32 High, u32 Low open row */
	KRPLAY_INT,	/* SH2Core->notifyInterrupt(the CPU) */
	KRPLAY_HASH	/* u32 of both Work RAMs */
};
/* start state: every field of both CPUs (u32 each), their address and data arrays, the rows, then each Work RAM packed:
   (u32 zero bytes, u32 length, the bytes) until 1 MB */

/* the fields of SH2_struct a replay needs (not: instruction, doNotInterrupt, cdiff, pointers, debugger) */
typedef struct { uint16_t off; uint8_t size; } krplay_field;
extern const krplay_field krplay_fields[];
extern const unsigned krplay_nfields, krplay_f_ira;	/* interruptReturnAddress: more than a store to set */
uint32_t krplay_get(const struct SH2_struct_s *sh, unsigned f);
void krplay_set(struct SH2_struct_s *sh, unsigned f, uint32_t v);
uint32_t krplay_layout(void);		/* a hash of the table: a log of another layout is refused */
uint32_t krplay_state_hash(const struct SH2_struct_s *sh);
uint32_t krplay_ram_hash(void);
uint32_t krplay_bios_hash(void);

/* the bus lists of every page but Work RAM and BIOS replaced by these handlers; put back (returns the pages that had
   changed meanwhile) */
int krplay_lists_set(int player);	/* 0, or -1 (no memory) */
unsigned krplay_lists_restore(void);
/* the player's side of an access: returns the value of a load */
extern uint32_t (*krplay_access)(int write, int size, uint32_t addr, uint32_t v);

/* recording starts at the next slice. A file, or a buffer (krplay_used: its length; 0 after an overflow) */
int krplay_open(const char *path);
void krplay_mem(void *buf, uint32_t size);
extern uint32_t krplay_used;
extern unsigned krplay_hash_every;
/* own programs (krprog.h): no BIOS: an access to the ROM or a slice that ends in it makes the recording BAD, the log says so and
   its player refuses one too. Set before krplay_open; the player sets it from the log */
extern int krplay_nobios;
/* called once, at the next slice of either CPU, before it and before anything is recorded; krplay_hold: nothing is
   recorded until krplay_go; krplay_stop: the recording ends with the running slice */
extern void (*krplay_first)(void);
void krplay_hold(void);
void krplay_go(void);
void krplay_stop(void);
int krplay_prog(const char *path);	/* krprog.h krprog_load */
/* ends the recording; the KRPLAY result line through line(). 0, or 1 (nothing recorded, a write failed, pages of the
   bus lists replaced meanwhile) */
int krplay_report(const char *label, void (*line)(const char *));
#endif
