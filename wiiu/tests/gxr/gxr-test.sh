#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# gxr-test.sh: the renderer's x86 tests (README.md here) in Docker (image kronos-wiiu: gcc, cmake, Mesa llvmpipe;
# CTX=<context> for another Docker host). Builds gxcore's GL twin (wiiu/gxcore) and each test with the renderer files
# it needs (gxr_vdp2.c, gxr_vdp1.c, gxr_gpu.c, gxr_shaders.c, gxr_present.c; no core), runs them under Mesa (EGL
# surfaceless). Log: wiiu/build/gxr-test/log.txt (GXR_TEST_OUT). Last line: GXR-TEST summary ... result=pass|fail.
set -uo pipefail
cd "$(dirname "$0")/../../.."
OUT=${GXR_TEST_OUT:-$PWD/wiiu/build/gxr-test}
CTX_ARG=${CTX:+--context $CTX}
rm -rf "$OUT" && mkdir -p "$OUT"
echo "gxr-test: in Docker${CTX:+ ($CTX)} $(date +%T)" >&2
{ find yabause/src -name '*.h' -not -path '*/android/*'; printf '%s\n' wiiu/video wiiu/gxcore wiiu/include wiiu/tests/gxr; } |
tar -cf - -T - |
docker $CTX_ARG run --rm -i --platform linux/amd64 --cpus ${GXR_TEST_CPUS:-2} --memory ${GXR_TEST_MEM:-1g} --entrypoint sh "${KRONOS_IMAGE:-kronos-wiiu}" -c '
  mkdir -p /t/out && cd /t && tar -xf - || exit 9
  {
    echo "GXRT gxcore build $(date +%T)"
    cmake -S wiiu/gxcore/lib -B /t/gxb -DGXCORE_BACKEND=gl -DCMAKE_BUILD_TYPE=Release > /t/out/gxcore.log 2>&1 &&
      cmake --build /t/gxb -j2 >> /t/out/gxcore.log 2>&1 || { echo "GXRT FAIL gxcore build"; tail -20 /t/out/gxcore.log; }
    INC="-Iwiiu/video -Iwiiu/include -Iwiiu/gxcore/lib/include $(find yabause/src -type d -name include -not -path "*/android/*" -not -path "*/crt/*" | sed "s/^/-I/" | tr "\n" " ")"
    echo "GXRT test build $(date +%T)"
    gcc -std=gnu99 -O1 -Wall -DKRONOS_GX2 -DGXC_BACKEND_GL=1 $INC wiiu/tests/gxr/gxr_bmpls_test.c wiiu/video/gxr_vdp2.c \
        wiiu/video/gxr_vdp1.c wiiu/video/gxr_gpu.c wiiu/video/gxr_shaders.c /t/gxb/libgxcore.a -lEGL -lGL -lm -lpthread \
        -o /t/gxr_bmpls_test 2> /t/out/build.log && echo "GXRT build ok" || { echo "GXRT FAIL build"; grep -E "error|undefined" /t/out/build.log | head -20; }
    gcc -std=gnu99 -O1 -Wall -DKRONOS_GX2 -DGXC_BACKEND_GL=1 $INC wiiu/tests/gxr/gxr_aspect_test.c wiiu/video/gxr_present.c \
        /t/gxb/libgxcore.a -lEGL -lGL -lm -lpthread -o /t/gxr_aspect_test 2>> /t/out/build.log && echo "GXRT aspect build ok" ||
      { echo "GXRT FAIL aspect build"; grep -E "error|undefined" /t/out/build.log | head -20; }
    echo "GXRT warnings: $(grep -c "warning:" /t/out/build.log)"
    if [ -x /t/gxr_bmpls_test ]; then
      echo "== bmpls (linear read, the fix)"; /t/gxr_bmpls_test; echo "GXRT bmpls exit=$?"
      echo "== bmpls old (switch off: the old wrap must show)"; /t/gxr_bmpls_test old; echo "GXRT bmpls_old exit=$?"
    fi
    if [ -x /t/gxr_aspect_test ]; then
      echo "== aspect (display shape)"; /t/gxr_aspect_test; echo "GXRT aspect exit=$?"
      echo "== aspect old (fit by dot counts: the squish must show)"; /t/gxr_aspect_test old; echo "GXRT aspect_old exit=$?"
    fi
  } > /t/out/log.txt 2>&1
  tar -C /t/out -cf - .
' | tar -C "$OUT" -xf -
cat "$OUT/log.txt" 2>/dev/null | grep -v "^GXR \|^$"
pass=$(grep -c "GXRT RESULT PASS" "$OUT/log.txt" 2>/dev/null)
fail=$(grep -c "GXRT RESULT FAIL\|GXRT FAIL" "$OUT/log.txt" 2>/dev/null)
r=fail; [ "$pass" = 4 ] && [ "$fail" = 0 ] && r=pass
echo "GXR-TEST summary pass=$pass fail=$fail result=$r"
[ $r = pass ]
