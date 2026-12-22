#!/bin/sh
# Wii U port of Kronos: build kronos_bench in Docker (from the repo root), after wiiu/build-core.sh.
#   wiiu/build-bench.sh wiiu  [make args]   -> wiiu/build/bench/kronos_bench.{elf,rpx,wuhb}   (core: build-core.sh wiiu)
#   wiiu/build-bench.sh linux [make args]   -> wiiu/build/bench/kronos_bench_host             (core: build-core.sh x86)
# Make args: BUILD_ID=<tag> NAME=<app name> CONTENT=<dir under the repo, as /src/...>
#            GX2=1 when the core was built with GX2=1 (the GX2 renderer: links CafeGLSL / EGL + GL)
set -e
cd "$(dirname "$0")/.."
T=${1:-wiiu}; shift || true
CTX_ARG=${CTX:+--context $CTX}   # CTX=<docker context>: another Docker host (default: the current context)
# KRONOS_IMAGE / KRONOS_IMAGE_X86: the build images, as build-core.sh
case "$T" in
wiiu)  IMG=${KRONOS_IMAGE:-kronos-wiiu}; CORE=/src/wiiu/build/kronos_core_wiiu_m1.a; GXA=/src/wiiu/build/gxcore_wiiu_m1.a   # the core with the measurement
       [ -f wiiu/build/kronos_core_wiiu_m1.a ] || { echo "no wiiu/build/kronos_core_wiiu_m1.a: wiiu/build-core.sh wiiu (without KR_RELEASE=1)"; exit 1; } ;;
linux) IMG=${KRONOS_IMAGE_X86:-${KRONOS_IMAGE:-kronos-wiiu}}; CORE=/src/wiiu/build/x86tree/yabause/src/libretro/kronos_libretro_x86.a; GXA=/src/wiiu/build/gxcore_x86.a ;;
*) echo "targets: wiiu | linux"; exit 1 ;;
esac
# GX2=1 (a core built with the GX2 renderer): the link takes gxcore (wiiu/build/gxcore_*.a from build-core.sh) and,
# on the Wii U, CafeGLSL (gxcore's run-time compiler in this diag build); Linux EGL + GL
CGMOUNT=; [ -n "${CAFEGLSL_DIR:-}" ] && CGMOUNT="-v $CAFEGLSL_DIR:/opt/cafeglsl:ro"   # a local CafeGLSL over the image's
docker $CTX_ARG run --rm -v "$PWD":/src $CGMOUNT -w /src/wiiu/bench --entrypoint sh "$IMG" -c "
  set -e
  make $T CORE_A=$CORE GXCORE_A=$GXA OUT=/src/wiiu/build/bench $* > /src/wiiu/build/bench-$T.log 2>&1 || { grep -E 'error|Error|undefined' /src/wiiu/build/bench-$T.log | head -40; exit 1; }
  ls -la /src/wiiu/build/bench | grep -v obj"
