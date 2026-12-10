#!/bin/sh
# Wii U port of Kronos: check the recompiler's instruction decoder (krppc_kind.c) against Kronos's generated
# handler table (sh2_functions.inc): every one of the 65536 words must get the handler Kronos gives it.
# Runs in Docker (image kronos-wiiu, wiiu/Dockerfile), from the repo root: wiiu/tools/krppc-kind-check.sh
set -e
cd "$(dirname "$0")/../.."
docker ${CTX:+--context $CTX} run --rm -v "$PWD":/src -w /tmp --entrypoint sh "${KRONOS_IMAGE_X86:-${KRONOS_IMAGE:-kronos-wiiu}}" -c '
  S=/src/yabause/src/core/sh2 W=/src/wiiu
  gcc -O1 -DKRPPC_KIND_TEST -I$W/sh2_ppc -o kind $W/sh2_ppc/krppc_kind.c && ./kind > mine.txt
  python3 - $S/sh2_kronos/include/sh2_functions.inc > kronos.txt <<PY
import re, sys
src = open(sys.argv[1]).read()
name = {}
for m in re.finditer(r"void FASTCALL call_(\d+)_(\d+)_(\d+)_(\d+)\(SH2_struct\* sh\)\n\{\n  (SH2\w+)\(", src):
    a, b, c, d = (int(x) for x in m.group(1, 2, 3, 4))
    w = (a << 12) | (b << 8) | (c << 4) | d
    name.setdefault(w, m.group(5))
for w in range(0x10000):
    print("%04x %s" % (w, name.get(w, "SH2undecoded")))
PY
  if diff mine.txt kronos.txt > d.txt; then echo "KIND CHECK OK (65536 words)"; else echo "KIND CHECK FAILED: $(grep -c "^<" d.txt) words"; head -20 d.txt; fi'
