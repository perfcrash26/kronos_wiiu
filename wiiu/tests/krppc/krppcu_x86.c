/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu x86 main: krppc_unit [case,case,...] [-a] [-c] [-s seeds] [-x scale] [-p dir] [-k f4l=0|1] [-k f5=0|1] [-k scudsp=0|1], or -g log -b bios [-r report] [-k f4l=0|1] [-k f5=0|1] [-k scudsp=0|1]
 * (krppcu_game.c); -k f5=0|1 sets F5 for every case (default 1; -f5 = -k f5=1); -k scudsp=0|1 the SCU DSP fast run for
 * every case (kr_scu_dsp, default 1; D1a-D1c run both interpreters themselves); the sink is stdout; exit status = failed
 * cases (-c: the console profile, as krppcu.wuhb runs it). -p: writes the images of the own programs (krppcu_progs.c) there.
 * Generated code runs in the PowerPC simulator (krppc_sim.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include "krppcu.h"
#include "krppcu_progs.h"
#include "krppcu_play.h"

extern int krblk_revive;	/* krblk.h: F5 (-k f5=0|1; default 1) */
extern int kr_scu_dsp;	/* krfast.h: the SCU DSP fast run (-k scudsp=0|1; default 1) */

#ifndef KRPPCU_BUILD
#define KRPPCU_BUILD "dev"
#endif

static void crashed(int sig)
{
	static const char m[] = "krppcu: CRASH in ";
	(void)!write(1, m, sizeof(m) - 1);
	(void)!write(1, krppcu_where, strlen(krppcu_where));
	(void)!write(1, "\n", 1);
	_exit(128 + sig);
}

static void out(const char *line)
{
	puts(line);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	const char *only = NULL, *log = NULL, *bios = NULL, *rep = NULL;
	int i, all = 0, seeds_given = 0;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-c"))
			krppcu_profile = 1;
		else if (!strcmp(argv[i], "-a"))
			all = 1;
		else if (!strcmp(argv[i], "-f5"))
			krblk_revive = 1;	/* = -k f5=1 */
		else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
			krppcu_seeds = (unsigned)atoi(argv[++i]);
			seeds_given = 1;
		} else if (!strcmp(argv[i], "-x") && i + 1 < argc)
			krppcu_scale = (unsigned)atoi(argv[++i]);
		else if (!strcmp(argv[i], "-p") && i + 1 < argc)
			return krprog_write_all(argv[i + 1]);
		else if (!strcmp(argv[i], "-g") && i + 1 < argc)
			log = argv[++i];
		else if (!strcmp(argv[i], "-b") && i + 1 < argc)
			bios = argv[++i];
		else if (!strcmp(argv[i], "-r") && i + 1 < argc)
			rep = argv[++i];
		else if (!strcmp(argv[i], "-k") && i + 1 < argc && !strncmp(argv[i + 1], "f4l=", 4))
			krppcu_f4l = atoi(argv[++i] + 4);	/* F4L: 0 or 1 alone, else both halves */
		else if (!strcmp(argv[i], "-k") && i + 1 < argc && !strncmp(argv[i + 1], "f5=", 3))
			krblk_revive = atoi(argv[++i] + 3) != 0;	/* F5 for every case (and -g replays) */
		else if (!strcmp(argv[i], "-k") && i + 1 < argc && !strncmp(argv[i + 1], "scudsp=", 7))
			kr_scu_dsp = atoi(argv[++i] + 7) != 0;	/* every case (D1a-D1c run both interpreters themselves) */
		else if (argv[i][0] != '-')
			only = argv[i];
		else {
			fprintf(stderr, "usage: krppc_unit [case,case,...] [-a] [-c] [-s seeds] [-x scale] [-p dir] [-k f4l=0|1] [-k f5=0|1] [-k scudsp=0|1] | -g log -b bios [-r report] [-k f4l=0|1] [-k f5=0|1] [-k scudsp=0|1]\n");
			return 2;
		}
	}
	if (krppcu_profile && !seeds_given)
		krppcu_seeds = 2;	/* the console default (krppcu_wiiu.c) */
	if (!krppcu_seeds)
		krppcu_seeds = 1;
	if (!krppcu_scale)
		krppcu_scale = 1;
	krppcu_sink = out;
	out(krblk_revive ? "krppcu: f5=1 for every case" : "krppcu: f5=0 for every case (krblk_revive off)");
	if (!kr_scu_dsp)
		out("krppcu: scudsp=0 for every case (kr_scu_dsp off)");
	if (krppcu_f4l == 0 || krppcu_f4l == 1) {	/* the key for every case too (the F4L cases run that half only) */
		krppcu_f4l_set(krppcu_f4l);
		out(krppcu_f4l ? "krppcu: f4l=1 for every case" : "krppcu: f4l=0 for every case (krppc_poll_loops off)");
	}
	{   /* on its own stack: a runaway recursion crashes too */
		static char alt[65536];
		stack_t ss = { alt, 0, sizeof(alt) };
		struct sigaction sa;
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = crashed;
		sa.sa_flags = SA_ONSTACK;
		sigaltstack(&ss, NULL);
		sigaction(SIGSEGV, &sa, NULL);
		sigaction(SIGABRT, &sa, NULL);
		sigaction(SIGBUS, &sa, NULL);
	}
	if (log && bios)
		return krppcu_game(log, bios, rep);
	return krppcu_run_all(only, all, KRPPCU_BUILD) ? 1 : 0;
}
