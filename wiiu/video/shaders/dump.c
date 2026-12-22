/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* host tool for build-gsh.sh: writes <dir>/<name>.vert / .frag (gxcore's GX2 prelude + the program's text) for every
 * entry of the program table, and prints "<id> <name> <hash>" lines (gxr_shaders.h: the .gsh source hash). */
#include <stdio.h>
#include "gxcore/prelude.h"
#include "gxr_shaders.h"

static int put(const char *dir, const char *name, const char *ext, const char *pre, const char *src)
{
	char path[512];
	FILE *f;
	snprintf(path, sizeof(path), "%s/%s.%s", dir, name, ext);
	f = fopen(path, "w");
	if (!f)
		return 0;
	fputs(pre, f);
	fputs(src, f);
	return fclose(f) == 0;
}

int main(int argc, char **argv)
{
	const char *pre = gxc_prelude_text(GXC_PRELUDE_GX2, 0);
	int i;
	if (argc < 2)
		return 2;
	for (i = 0; i < GXR_P_N; i++) {
		const struct gxr_shader_src *s = &gxr_shader_src[i];
		if (!put(argv[1], s->name, "vert", pre, s->vs) || !put(argv[1], s->name, "frag", pre, s->fs))
			return 1;
		printf("%d %s %016llx\n", i, s->name, (unsigned long long)gxr_shader_hash(pre, s->vs, s->fs));
	}
	return 0;
}
