# gxcore (copy)

The GX2 helper library the renderer builds on (GX2=1): `lib/` of the gxlab repository, branch `lib`, at commit
`a4994bb54f825efa243d449fecbc17d06f8da2c8` (also `wiiu/gxcore.pin`), plus the local addition below. Only the
library's build file, headers and sources are here (`lib/CMakeLists.txt`, `lib/include`, `lib/src`); gxlab's tests,
shader sources and tools stay in gxlab.

gxcore is the port authors' own code, written in the same workspace as this port, and is included here under the
port's licence: GPL-2.0-or-later (`yabause/COPYING`).

Local addition (not in gxlab yet; carry it over to branch `lib` before the next update):
- present display size (2026-12-22): `gxc_present_set_display_size` and `gxc_present_fit` (`gx.h`), the fit in
  `src/common/present_fit.c` (all back-ends; `src/gx2/present.c` uses it), GL no-op. Unset (0 x 0) the present is as
  at the pinned commit. Kronos sets a Saturn picture's display shape (`wiiu/video/gxr_present.c`).

To update: replace `lib/` with the new commit's `lib/CMakeLists.txt`, `lib/include` and `lib/src`, and set
`GXCORE_PIN` in `wiiu/gxcore.pin` to that commit. `GXCORE_DIR=<gxlab checkout>` builds against a checkout instead
(`wiiu/gxcore.sh`); a checkout at the pin lacks the local addition.
