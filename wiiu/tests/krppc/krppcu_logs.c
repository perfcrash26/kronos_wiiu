/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: the checked-in logs (play/, one LOG(<name>) per file in play_logs.inc, written by the Makefile) as data of the runner. */
#include "krppcu_progs.h"

#define LOG(n) __asm__(".section .rodata\n.balign 4\n.global krppcu_log_" #n "\nkrppcu_log_" #n ":\n.incbin \"play/" #n ".krpl\"\n" \
		       ".global krppcu_end_" #n "\nkrppcu_end_" #n ":\n.byte 0\n.balign 4\n.previous\n"); \
	extern const uint8_t krppcu_log_##n[], krppcu_end_##n[];
#include "play_logs.inc"
#undef LOG
#define LOG(n) { #n, krppcu_log_##n, krppcu_end_##n },
const krppcu_log_file krppcu_logs[] = {
#include "play_logs.inc"
	{ 0, 0, 0 }
};
