/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppc_unit_nolink: the same runner with krppc_link wrapped (-Wl,--wrap=krppc_link) to what it is with
 * -DKRPPC_LINK=0: it links nothing, every direct jump goes back to the dispatcher (README.md). */
#include "krppcu.h"

void __wrap_krppc_link(u32 rec, krblk *target)
{
	(void)rec;
	(void)target;
}

/* krppcu_game.c: every block entry of this runner goes through the dispatcher (the F4L turns need that) */
int krppcu_nolink = 1;
