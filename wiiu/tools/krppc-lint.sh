#!/bin/sh
# Wii U port of Kronos: source rules of the SH-2 to PowerPC recompiler (wiiu/sh2_ppc), run by the unit tests' makefile
# before they build (wiiu/tests/krppc/Makefile).
#   T (SR bit 0) and the rest of SR are read and written by generated code only through krppc_sr.h: no OFF_SR, and no
#   offset of regs.SR, in any other file.
# Exceptions: ALLOW below, "<file>|<the line, blanks squeezed>|<why>": the line must match whole, and must be there.
#   wiiu/tools/krppc-lint.sh [directory]     (default: wiiu/sh2_ppc) exit 0 clean, 1 a violation
# It checks itself first on a planted violation.
set -eu
DIR=${1:-$(cd "$(dirname "$0")/.." && pwd)/sh2_ppc}

ALLOW='krppc_int.h|#define OFF_SR ((int)offsetof(SH2_struct, regs.SR))|the definition the helpers use
krppc_int.h|return (off >= OFF_R(0) && off <= OFF_R(15)) || off == OFF_SR || off == OFF_GBR || off == OFF_VBR |||the register mirrors: which context fields may be mirrored, no access'

# lint <dir>: the violations, one per line; nothing when clean
lint() {
  ( cd "$1" && grep -nE 'OFF_SR|offsetof *\(.*[.]SR' -- *.c *.h | grep -v '^krppc_sr\.h:' ) | while IFS= read -r hit; do
    f=${hit%%:*}; rest=${hit#*:}; text=$(printf '%s' "${rest#*:}" | sed 's/[ 	][ 	]*/ /g; s/^ //; s/ $//')
    printf '%s\n' "$ALLOW" | { ok=0; while IFS= read -r a; do
      case $a in "$f|$text|"*) ok=1 ;; esac; done; [ $ok = 1 ]; } || echo "$f:${rest%%:*}: SR outside krppc_sr.h: $text"
  done
  printf '%s\n' "$ALLOW" | while IFS= read -r a; do
    f=${a%%|*}; t=${a#*|}; t=${t%|*}
    sed 's/[ 	][ 	]*/ /g; s/^ //; s/ $//' "$1/$f" | grep -qxF -- "$t" || echo "$f: exception no longer there: $t"
  done
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp "$DIR"/*.c "$DIR"/*.h "$tmp/"
bad=$(lint "$tmp")
if [ -n "$bad" ]; then
  printf '%s\n' "$bad" | sed 's/^/krppc-lint: /'
  exit 1
fi
printf '   LDX(X9, OFF_SR);\n' >> "$tmp/krppc_ops.c"
[ "$(lint "$tmp" | wc -l)" -eq 1 ] || { echo "krppc-lint: a planted violation is not caught"; exit 1; }
echo "krppc-lint: clean"
