/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: an own SH-2 program on the emulator's real devices (bench prog=<image>), to record with play=w:<file>.
 *
 * CONTRACT
 *   Image  written by the unit suite (wiiu/tests/krppc/krppcu_progs.c, krppc_unit -p <dir>), big-endian: KRPROG_MAGIC, u32 flags,
 *          R0-R15 SR GBR VBR MACH MACL PR PC of the master, the same of the slave, then chunks (u32 address in Work RAM, u32
 *          length, the bytes), u32 0.
 *   Load   at the first slice after the power-on reset, before the SH-2s ran one instruction: Work RAM cleared, the image
 *          put in, the BIOS ROM cleared, yabsys.emulatebios set (the slave's start address then comes from Work RAM).
 *   Port   64 KB of the address map no device has, KRPROG_PORT, long stores:
 *            +0  raise SCU interrupt n (the order of scu.c ScuInterrupt[]): the sources no device of the core raises
 *            +4  a mark: nothing happens, the log has the value
 *            +8  the recording begins with the next slice (before it the program gets its devices ready)
 *            +C  it ends with this slice
 *          loads: 0. */
#ifndef KRPROG_H
#define KRPROG_H
#define KRPROG_MAGIC 0x4B525047u	/* "KRPG" */
#define KRPROG_SLAVE 1u			/* flags: the slave runs from the start */
#define KRPROG_PORT 0x25000000u
#define KRPROG_RAISE 0x0u
#define KRPROG_MARK 0x4u
#define KRPROG_GO 0x8u
#define KRPROG_STOP 0xCu
#define KRPROG_REGS 23
/* after krplay_open: 0, or -1 (no such file, not an image) */
int krprog_load(const char *path);
#endif
