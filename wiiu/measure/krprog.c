/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16: own programs on the real devices: see krprog.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "scu.h"
#include "yabause.h"
#include "krplay.h"
#include "krprog.h"

static uint8_t *image;
static size_t image_size;

static uint32_t at(size_t i)
{
	return i + 4 > image_size ? 0 :
	       (uint32_t)image[i] << 24 | (uint32_t)image[i + 1] << 16 | (uint32_t)image[i + 2] << 8 | image[i + 3];
}

static void (*const raise_fn[30])(void) = {	/* scu.c ScuInterrupt[] */
	ScuSendVBlankIN, ScuSendVBlankOUT, ScuSendHBlankIN, ScuSendTimer0, ScuSendTimer1, ScuSendDSPEnd, ScuSendSoundRequest,
	ScuSendSystemManager, ScuSendPadInterrupt, ScuSendExternalInterrupt00, ScuSendExternalInterrupt01,
	ScuSendExternalInterrupt02, ScuSendExternalInterrupt03, ScuSendLevel2DMAEnd, ScuSendLevel1DMAEnd, ScuSendLevel0DMAEnd,
	ScuSendExternalInterrupt04, ScuSendExternalInterrupt05, ScuSendExternalInterrupt06, ScuSendExternalInterrupt07,
	ScuSendDMAIllegal, ScuSendDrawEnd, ScuSendExternalInterrupt08, ScuSendExternalInterrupt09, ScuSendExternalInterrupt10,
	ScuSendExternalInterrupt11, ScuSendExternalInterrupt12, ScuSendExternalInterrupt13, ScuSendExternalInterrupt14,
	ScuSendExternalInterrupt15
};

static u32 FASTCALL port_rl(SH2_struct *sh, u8 *m, u32 a) { (void)sh; (void)m; (void)a; return 0; }
static void FASTCALL port_wl(SH2_struct *sh, u8 *m, u32 a, u32 v)
{
	(void)sh;
	(void)m;
	switch (a & 0xFFFF) {
	case KRPROG_RAISE:
		if (v < 30)
			raise_fn[v]();
		break;
	case KRPROG_GO: krplay_go(); break;
	case KRPROG_STOP: krplay_stop(); break;
	}
}

static void set_regs(SH2_struct *sh, size_t p)
{
	int i;
	for (i = 0; i < 16; i++)
		sh->regs.R[i] = at(p + 4u * (size_t)i);
	sh->regs.SR.all = at(p + 64);
	sh->regs.GBR = at(p + 68);
	sh->regs.VBR = at(p + 72);
	sh->regs.MACH = at(p + 76);
	sh->regs.MACL = at(p + 80);
	sh->regs.PR = at(p + 84);
	sh->regs.PC = at(p + 88);
}

static void load(void)
{
	const unsigned page = KRPROG_PORT >> 16 & 0xFFF;
	size_t p = 8 + 2 * 4 * KRPROG_REGS;
	uint32_t a, n, i;

	memset(BiosRom, 0, 0x80000);
	memset(HighWram, 0, 0x100000);
	memset(LowWram, 0, 0x100000);
	while ((a = at(p)) != 0) {
		u8 *const m = (a & 0x1FF00000) == 0x00200000 ? LowWram : HighWram;
		n = at(p + 4);
		p += 8;
		for (i = 0; i < n && p < image_size; i++, p++)
			T2WriteByte(m, (a + i) & 0xFFFFF, image[p]);
	}
	set_regs(MSH2, 8);
	set_regs(SSH2, 8 + 4 * KRPROG_REGS);
	yabsys.emulatebios = 1;
	yabsys.IsSSH2Running = at(4) & KRPROG_SLAVE ? 1 : 0;
	ReadLongList[page] = CacheReadLongList[page] = port_rl;
	WriteLongList[page] = CacheWriteLongList[page] = port_wl;
	SH2WriteNotify(MSH2, 0x00200000u, 0x100000);
	SH2WriteNotify(MSH2, 0x06000000u, 0x100000);
	free(image);
	image = NULL;
}

int krprog_load(const char *path)
{
	FILE *f = fopen(path, "rb");
	long n;
	if (!f)
		return -1;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	rewind(f);
	image_size = n > 0 && (image = malloc((size_t)n)) ? fread(image, 1, (size_t)n, f) : 0;
	fclose(f);
	if (image_size < 12 + 2 * 4 * KRPROG_REGS || at(0) != KRPROG_MAGIC)
		return -1;
	krplay_first = load;
	krplay_hold();
	return 0;
}
