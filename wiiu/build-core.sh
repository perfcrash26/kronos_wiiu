#!/bin/sh
# Wii U port of Kronos: build the core library in Docker (from the repo root).
#   wiiu/build-core.sh wiiu [make args]   Wii U static library, in the source tree (image kronos-wiiu, wiiu/Dockerfile)
#                                          -> yabause/src/libretro/kronos_libretro_wiiu.a
#   wiiu/build-core.sh x86 [make args]    x86 Linux NULLVID core, the hash reference (the same image), built in a
#                                          copy of the sources (wiiu/build/x86tree) so both builds keep their objects
#                                          -> wiiu/build/x86tree/yabause/src/libretro/kronos_libretro.so and
#                                             kronos_libretro_x86.a (the same objects, for kronos_bench)
# KR_RELEASE=1 (or KR_MEASURE=0): the core without the measurement, for the release player (wiiu/kronos.mk). The
# Wii U archive is also copied to wiiu/build/kronos_core_wiiu_m<KR_MEASURE>.a: m1 for kronos_bench and the diag player,
# m0 for the release player (wiiu/build-player.sh picks the one it needs). The x86 core always has the measurement.
# Make args: for example STRICT_FP=1. The objects are cleaned when the target or the args change (no header
# dependencies in the core's makefile: CLEAN=1 forces it). Logs: wiiu/build/<target>.log
set -e
cd "$(dirname "$0")/.."
T=${1:-wiiu}; shift || true
CTX_ARG=${CTX:+--context $CTX}   # CTX=<docker context>: another Docker host (default: the current context)
# KRONOS_IMAGE=<image>: the build image (default kronos-wiiu, wiiu/Dockerfile); KRONOS_IMAGE_X86 for the x86 build
KEY="$T $*"
mkdir -p wiiu/build
M=1; case " $* " in *" KR_RELEASE=1 "*|*" KR_MEASURE=0 "*) M=0 ;; esac   # the Wii U core with the measurement (1) or not
case "$T" in
wiiu) IMG=${KRONOS_IMAGE:-kronos-wiiu}; MK="platform=wiiu"; TREE=/src; EXTRA="cp kronos_libretro_wiiu.a /src/wiiu/build/kronos_core_wiiu_m$M.a" ;;
x86)  IMG=${KRONOS_IMAGE_X86:-${KRONOS_IMAGE:-kronos-wiiu}}; MK="platform=unix NULLVID=1 HAVE_CDROM=1 KR_MEASURE=1"; TREE=/src/wiiu/build/x86tree
      EXTRA="make $MK $* STATIC_LINKING=1 TARGET=kronos_libretro_x86.a >> /src/wiiu/build/$T.log 2>&1" ;;
*) echo "targets: wiiu | x86"; exit 1 ;;
esac
# GX2=1 on the Wii U compiles against CafeGLSL: the image's pinned release in /opt/cafeglsl (wiiu/Dockerfile);
# CAFEGLSL_DIR=<dir> mounts a local wiiu-ppc install over it
CGMOUNT=; [ -n "${CAFEGLSL_DIR:-}" ] && CGMOUNT="-v $CAFEGLSL_DIR:/opt/cafeglsl:ro"   # a local CafeGLSL over the image's
# GX2=1: the renderer builds on gxcore (wiiu/gxcore, wiiu/gxcore.pin, wiiu/gxcore.sh): its headers for the core, and the library
# itself by its own CMake into wiiu/build/gxcore_wiiu_m<M>.a (m1: with the run-time shader compiler, diag; m0: without,
# release) or wiiu/build/gxcore_x86.a (the GL twin), which the frontends link (build-bench.sh, build-player.sh)
GXMOUNT=; GXMK=; GXLIB=true
case " $* " in *" GX2=1 "*)
  . wiiu/gxcore.sh
  GXMK="GXCORE_DIR=$GXC"; [ $T = x86 ] && GXMK="$GXMK GXCORE_LIB=/src/wiiu/build/gxcore_x86.a"
  if [ $T = wiiu ]; then RC=OFF FT=OFF; [ $M = 1 ] && RC=ON FT=ON   # m0 (release): no run-time compiler, no frame timer
    GXLIB="/opt/devkitpro/portlibs/wiiu/bin/powerpc-eabi-cmake -S $GXC/lib -B /src/wiiu/build/gxcore-wiiu-m$M -G Ninja -DCMAKE_BUILD_TYPE=Release -DGXCORE_RUNTIME_COMPILER=$RC -DGXCORE_FRAME_TIMER=$FT -DGXCORE_CAFEGLSL=/opt/cafeglsl > /src/wiiu/build/gxcore-$T.log 2>&1 && ninja -C /src/wiiu/build/gxcore-wiiu-m$M >> /src/wiiu/build/gxcore-$T.log 2>&1 && cp /src/wiiu/build/gxcore-wiiu-m$M/libgxcore.a /src/wiiu/build/gxcore_wiiu_m$M.a"
  else
    GXLIB="cmake -S $GXC/lib -B /src/wiiu/build/gxcore-x86 -DGXCORE_BACKEND=gl -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON > /src/wiiu/build/gxcore-$T.log 2>&1 && cmake --build /src/wiiu/build/gxcore-x86 -j4 >> /src/wiiu/build/gxcore-$T.log 2>&1 && cp /src/wiiu/build/gxcore-x86/libgxcore.a /src/wiiu/build/gxcore_x86.a"
  fi ;;
esac
# the x86 archive for kronos_bench: the same objects and make arguments
[ $T = x86 ] && EXTRA="make $MK $* $GXMK STATIC_LINKING=1 TARGET=kronos_libretro_x86.a >> /src/wiiu/build/$T.log 2>&1"
docker $CTX_ARG run --rm -v "$PWD":/src $CGMOUNT $GXMOUNT -w /src --entrypoint sh "$IMG" -c "
  set -e
  if [ $T = x86 ]; then
    mkdir -p $TREE/yabause/src $TREE/wiiu
    rsync -a --delete --exclude '*.o' --exclude '*.a' --exclude '*.so' --exclude /android /src/yabause/src/ $TREE/yabause/src/
    rsync -a --delete --exclude '*.o' --exclude /build /src/wiiu/ $TREE/wiiu/
  fi
  cd $TREE/yabause/src/libretro
  # objects sit next to the sources: clean when the target or the arguments change
  # (the x86 archive is a separate make target that clean leaves behind: a stale vid_null member in it once took
  #  the place of the GX2 renderer, so it goes too)
  [ \"\$(cat $TREE/wiiu/build/last-target-$T 2>/dev/null)\" = \"$KEY\" ] && [ \"${CLEAN:-0}\" = 0 ] || { make $MK $* clean >/dev/null 2>&1; rm -f kronos_libretro_x86.a; } || true
  mkdir -p $TREE/wiiu/build && echo \"$KEY\" > $TREE/wiiu/build/last-target-$T
  [ -f ../core/m68k/musashi/m68kops.c ] || make CC=gcc platform=unix generate-files > /src/wiiu/build/gen.log 2>&1
  $GXLIB || { tail -20 /src/wiiu/build/gxcore-$T.log; exit 1; }
  make -j\$(nproc) $MK $* $GXMK > /src/wiiu/build/$T.log 2>&1 || { grep -E 'error|Error|undefined' /src/wiiu/build/$T.log | head -40; exit 1; }
  $EXTRA
  ls -la kronos_libretro*"
