#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, see yabause/COPYING)
# Write the licence files that ship inside the player app into OUTDIR. The player's Makefile runs this and bundles
# OUTDIR into the .wuhb (its content folder):
#   COPYING.txt              Kronos's licence (GPL version 2), verbatim (yabause/COPYING)
#   THIRD-PARTY-NOTICES.txt  everything else in the app, with its licence text
# Where each part comes from: wiiu/THIRD-PARTY-NOTICES-WiiU.md. Fails if any text is missing.
# usage: wiiu/make-notices.sh OUTDIR
set -e
OUT="${1:?usage: make-notices.sh OUTDIR}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/yabause/src"
mkdir -p "$OUT"

cp "$ROOT/yabause/COPYING" "$OUT/COPYING.txt"

N="$OUT/THIRD-PARTY-NOTICES.txt"
cat > "$N" <<'EOF'
Kronos Wii U - third-party notices

Kronos and this Wii U port are free software under the GNU General Public
License, version 2 or (at your option) any later version: COPYING.txt. The app
also contains the following software and font, each under its own licence,
reproduced below. Where each part comes from: wiiu/THIRD-PARTY-NOTICES-WiiU.md
in the source.

  libretro API and libretro-common ... MIT
  Musashi 68000 core ................. MIT-style
  PowerPC emitters (from nullDC) ..... MIT
  ST-V cartridge decryption (MAME) ... BSD 3-clause
  JUnzip ............................. public domain
  libchdr (CHD disc images) .......... BSD 3-clause
    FLAC ............................. BSD 3-clause (Xiph.Org)
    zlib ............................. zlib licence
    LZMA SDK ......................... public domain
  CafeGLSL (shader compiler) ......... MIT; Mesa's licences for Mesa's code
  wut (Wii U toolchain) .............. zlib licence
  Roboto font ........................ SIL Open Font License 1.1

The devkitPPC runtime (newlib, libgcc and libstdc++) is linked as well, under
newlib's BSD-style licences and the GCC Runtime Library Exception.

No Sega code or data is included: the Saturn BIOS and the games are supplied
by the user.
EOF

section() {   # section NAME
    printf '\n\n==============================================================================\n%s\n==============================================================================\n\n' "$1" >> "$N"
}
add() {       # add NAME FILE
    [ -f "$2" ] || { echo "make-notices: missing licence text for $1: $2" >&2; exit 1; }
    section "$1"
    cat "$2" >> "$N"
}
add_lines() { # add_lines NAME FILE FIRST LAST MARKER: lines FIRST-LAST of FILE, which must contain MARKER
    [ -f "$2" ] || { echo "make-notices: missing file for $1: $2" >&2; exit 1; }
    sed -n "$3,$4p" "$2" | grep -q "$5" || { echo "make-notices: licence text for $1 not at lines $3-$4 of $2" >&2; exit 1; }
    section "$1"
    sed -n "$3,$4p" "$2" >> "$N"
}
note() {      # note TEXT: a line before the next section's text
    printf '%s\n' "$1" >> "$N"
}

LRC="$SRC/libretro/libretro-common"
add_lines "libretro API (libretro.h) and libretro-common" "$LRC/include/libretro.h" 1 21 "Permission is hereby granted"
note ""
note "The libretro-common files in the app carry the same MIT notice, Copyright (C) 2010-2020 The RetroArch team."
add_lines "Musashi 68000 core"        "$SRC/core/m68k/musashi/m68k.h" 4 27 "Permission is hereby granted"
add       "PowerPC emitters (nullDC)" "$HERE/sh2_ppc/ppcemit/LICENSE.nulldc"
add       "ST-V cartridge decryption (from MAME)" "$HERE/licenses/MAME-decrypt-BSD-3-Clause.txt"
add_lines "JUnzip"                    "$SRC/tools/junzip/junzip.h" 1 4 "public domain"
add       "libchdr"                   "$SRC/tools/libchdr/LICENSE.txt"
add       "FLAC (in libchdr)"         "$SRC/tools/libchdr/deps/flac-1.3.2/COPYING.Xiph"
add_lines "zlib (in libchdr)"         "$SRC/tools/libchdr/deps/zlib-1.2.11/zlib.h" 1 24 "Permission is granted"
add_lines "LZMA SDK (in libchdr)"     "$SRC/tools/libchdr/deps/lzma-16.04/DOC/lzma-sdk.txt" 27 41 "public domain"
section "CafeGLSL"
note "CafeGLSL (https://github.com/Exzap/CafeGLSL), a GLSL compiler for the Wii U based"
note "on Mesa, is linked into the app. Its additions to Mesa are under the MIT licence"
note "below, reproduced as CafeGLSL ships it (upstream leaves the copyright line as a"
note "template). Mesa's own code is under the licences listed at"
note "https://docs.mesa3d.org/license.html (mostly MIT). CafeGLSL's README thanks exjam"
note "for permission to use Decaf's libgfd code."
note ""
[ -f "$HERE/licenses/CafeGLSL-LICENSE.txt" ] || { echo "make-notices: missing licence text for CafeGLSL" >&2; exit 1; }
cat "$HERE/licenses/CafeGLSL-LICENSE.txt" >> "$N"
add       "wut"                       "$HERE/licenses/wut-LICENSE.txt"
add       "Roboto font"               "$HERE/licenses/Roboto-OFL.txt"

echo "notices: $OUT/COPYING.txt $N"
