/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: own SH-2 programs for the devices of the emulator (P3). The source is here; kronos_bench runs the image on the real
 * devices and records the log (wiiu/measure/krprog.h, wiiu/tools/krppc-play-record.sh), the cases replay it (case_p3.c). */
#ifndef KRPPCU_PROGS_H
#define KRPPCU_PROGS_H
#include "krppcu_loop.h"

/* accesses a log must hold: for each address from lo to hi (exclusive) in steps of `step`, one of each size in ops
   (KRPPCU_ANY: one of any of them) */
enum { PR1 = 1, PR2 = 2, PR4 = 4, PW1 = 8, PW2 = 16, PW4 = 32, PRW1 = 9, PRW2 = 18, PRW4 = 36, PR = 7, PW = 56, PRW = 63, KRPPCU_ANY = 64 };
typedef struct {
	const char *what;
	u32 lo, hi, step;	/* physical addresses (any mirror counts) */
	u8 ops;
} krprog_need;
typedef struct {
	const char *name;	/* play/<name>.krpl */
	void (*build)(void);	/* krprog_image from the source */
	const krprog_need *need;
	const u16 *marks;	/* values stored to KRPROG_MARK that must be there, 0 ends */
	unsigned ints, ram, slices2;	/* least number of interrupts raised, Work RAM bytes written from outside, slices of the slave */
	const char *bench;	/* the bench's keys for this program */
} krprog;
extern const krprog krprogs[];
extern const unsigned krprog_count;

/* the image (krprog.h): 0, or -1 (the program does not assemble) */
#define KRPROG_IMAGE_MAX 0x8000u
extern u8 krprog_image[KRPROG_IMAGE_MAX];
extern u32 krprog_image_size;
int krprog_make(const krprog *p);
/* the image as Work RAM: High, Low (1 MB each, cleared first) */
void krprog_ram(u8 *high, u8 *low);
/* every image as <dir>/<name>.krpg and <dir>/list (name, the bench's keys): 0, or 1 */
int krprog_write_all(const char *dir);

/* the logs linked into the runner (Makefile: play/ *.krpl) */
typedef struct { const char *name; const uint8_t *at, *end; } krppcu_log_file;
extern const krppcu_log_file krppcu_logs[];	/* name NULL ends */
#endif
