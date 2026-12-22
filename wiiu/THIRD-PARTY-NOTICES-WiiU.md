# Kronos Wii U: third-party code and licences

Kronos and this port are free software under the GNU General Public License, version 2 or (at your option) any
later version: `yabause/COPYING`. The player app (`kronos_player.wuhb`) contains or links the parts below.
`wiiu/bench`, `wiiu/tools` are not part of the app.

`wiiu/make-notices.sh` (run by the player's Makefile, see [BUILDING-WiiU.md](BUILDING-WiiU.md)) collects the licence
texts below into `THIRD-PARTY-NOTICES.txt` and copies Kronos's licence as `COPYING.txt`; both are bundled inside
`kronos_player.wuhb` (its content folder). The build fails if a text is missing. Texts not found in the components'
own folders are kept in `wiiu/licenses/`.

| Part | Where | Origin | Licence | Text |
|---|---|---|---|---|
| Kronos (emulation core) | `yabause/src/` | the Kronos team (FCare and contributors), <https://github.com/FCare/Kronos> at `e21fe2f98`, built on Yabause / uoYabause (`yabause/AUTHORS`) | GPL-2.0-or-later | `yabause/COPYING` |
| ST-V cartridge decryption | `yabause/src/sys/memory/src/decrypt.c` | MAME (Andreas Naive, Olivier Galibert, David Haywood) | BSD-3-Clause | header of the file; full text `wiiu/licenses/MAME-decrypt-BSD-3-Clause.txt` |
| libretro API and libretro-common | `yabause/src/libretro/libretro-common/` | the RetroArch team | MIT | header of each file |
| Musashi 68000 core | `yabause/src/core/m68k/musashi/` | Karl Stenerud | MIT-style permission notice | `m68k.h` header, `musashi/readme.txt` |
| JUnzip | `yabause/src/tools/junzip/` | Joonas Pihlajamaa | public domain | `junzip.h` |
| libchdr | `yabause/src/tools/libchdr/` | Romain Tisserand and contributors (code from MAME, Aaron Giles) | BSD-3-Clause | `yabause/src/tools/libchdr/LICENSE.txt` |
| LZMA SDK 16.04 | `yabause/src/tools/libchdr/deps/lzma-16.04/` | Igor Pavlov | public domain | `DOC/lzma-sdk.txt` there |
| FLAC 1.3.2 (libFLAC decoder) | `yabause/src/tools/libchdr/deps/flac-1.3.2/` | Xiph.Org Foundation, Josh Coalson | BSD-3-Clause | `COPYING.Xiph` there |
| zlib 1.2.11 | `yabause/src/tools/libchdr/deps/zlib-1.2.11/` | Jean-loup Gailly, Mark Adler | zlib | `zlib.h` |
| SH-2 block cache, PowerPC recompiler, span scheduler | `wiiu/sh2_ppc/`, `wiiu/sched/` | this port | GPL-2.0-or-later | `yabause/COPYING` |
| PowerPC instruction emitters | `wiiu/sh2_ppc/ppcemit/` | nullDC4Wii / nulldc_wiiu `emitter/PPCEmit` (BenoitAdam94 and the nullDC authors) | MIT | `ppcemit/LICENSE.nulldc` |
| gxcore (GX2 helper library) | `wiiu/gxcore/` | the port authors' gxlab library (branch `lib`, commit in `wiiu/gxcore.pin`), copied unchanged | GPL-2.0-or-later | `yabause/COPYING` |
| Wii U frontend, GX2 renderer, player | `wiiu/` | this port (from the authors' Yabause, PCSX ReARMed and Citra Wii U ports) | GPL-2.0-or-later | `yabause/COPYING` |
| RAM cartridge game list | `wiiu/player/cart_db.c` | from Kronos's game database (`yabause/src/utils/src/db.c`) | GPL-2.0-or-later | `yabause/COPYING` |
| Roboto font (bitmap rendering) | `wiiu/player/ui/font_roboto.h` | Google (Christian Robertson) | SIL Open Font License 1.1 | `wiiu/licenses/Roboto-OFL.txt` |
| Kronos logo (menu art) | `wiiu/art/kronos-logo.png` (from `yabause/src/port/logo.svg`) | the Yabause / Kronos teams | as Kronos | `yabause/COPYING` |
| CafeGLSL (GLSL to GX2 shader compiler; linked in diag builds only, release builds load precompiled shaders) | release v1.0.0-rc1, <https://github.com/Exzap/CafeGLSL>, downloaded and checked by `wiiu/Dockerfile` (see [BUILDING-WiiU.md](BUILDING-WiiU.md)) | Exzap's CafeGLSL, a fork of Mesa | MIT for CafeGLSL's additions; Mesa's licences (mostly MIT, <https://docs.mesa3d.org/license.html>) for Mesa's code | `wiiu/licenses/CafeGLSL-LICENSE.txt`, see below |
| wut | linked library | the wut team, <https://github.com/devkitPro/wut> | zlib | `wiiu/licenses/wut-LICENSE.txt` |
| devkitPPC runtime (newlib, libgcc, libstdc++) | linked library | devkitPro, Red Hat and contributors, the GNU project | newlib BSD-style licences; GPL-3.0-or-later with the GCC Runtime Library Exception | (named here) |

**CafeGLSL's licence text:** `wiiu/licenses/CafeGLSL-LICENSE.txt` is CafeGLSL's `LICENSE` exactly as the
release and the upstream repository ship it (Mesa's `licenses/MIT`): its copyright line is the unfilled template
"Copyright (c) <year> <copyright holders>". Upstream names no other holder; its README says that CafeGLSL's
additions to Mesa are under MIT, points to Mesa's licence page for Mesa's code, and thanks exjam for permission to
use Decaf's libgfd code. The bundled notices say the same.

Not compiled into the app: Kronos's OpenGL renderer and its upscaling shaders (hq4x / xBRZ headers in
`yabause/src/core/video/opengl/`, which carry no licence notice), nanovg, the Qt and desktop ports.

No Sega code or data is included: the Saturn BIOS and the games are supplied by the user.
