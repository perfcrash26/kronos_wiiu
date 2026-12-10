/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* Wii U file reads below Aroma's FS hooks, see fsraw_wiiu.c. Its log lines go to blog (log_wiiu.h). */
#pragma once
#include <sys/types.h>
struct _reent;
extern int wiiu_fsraw_on;		/* 1 (default): raw FSA reads + local seeks; 0: plain wut */
extern volatile int wiiu_fsraw_state;	/* 0 untested, 1 self-test passed, -1 failed (plain reads) */
extern volatile uint32_t wiiu_fs_read_calls, wiiu_fs_read_bytes;	/* since the start, all threads */
extern volatile uint64_t wiiu_fs_read_ticks;
ssize_t wiiu_fs_read(struct _reent *r, void *fd, char *ptr, size_t len);
off_t wiiu_fs_seek(struct _reent *r, void *fd, off_t pos, int dir);
