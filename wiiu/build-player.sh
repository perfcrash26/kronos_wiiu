#!/bin/sh
# Wii U port of Kronos: build the player (wiiu/player) in Docker (from the repo root), after
#   wiiu/build-core.sh wiiu GX2=1               then  wiiu/build-player.sh [make args]               (diag, "Exp2 diag")
#   wiiu/build-core.sh wiiu GX2=1 KR_RELEASE=1  then  wiiu/build-player.sh KR_RELEASE=1 [make args]  (release, "Exp2")
#   -> wiiu/build/player/kronos_player.{elf,rpx,wuhb}
# The diag player logs and has the measurement built in (off); the release player logs nothing and has no measurement
# (wiiu/player/Makefile). The core comes from wiiu/build/kronos_core_wiiu_m1.a (diag) or _m0.a (release).
# Make args: BUILD_ID=<tag> (the tile reads "Kronos player <release> <tag>"). Log: wiiu/build/player-wiiu.log
# The .wuhb carries the licence texts (wiiu/make-notices.sh -> wiiu/build/player/content: COPYING.txt,
# THIRD-PARTY-NOTICES.txt), bundled by the player's Makefile with wuhbtool --content.
set -e
cd "$(dirname "$0")/.."
CTX_ARG=${CTX:+--context $CTX}   # CTX=<docker context>: another Docker host (default: the current context)
M=1; case " $* " in *" KR_RELEASE=1 "*) M=0 ;; esac
[ -n "${CORE_A:-}" ] || [ -f wiiu/build/kronos_core_wiiu_m$M.a ] || { echo "no wiiu/build/kronos_core_wiiu_m$M.a: build the core first (see above)"; exit 1; }
CORE=${CORE_A:-/src/wiiu/build/kronos_core_wiiu_m$M.a}
GXA=${GXCORE_A:-/src/wiiu/build/gxcore_wiiu_m$M.a}   # gxcore (build-core.sh GX2=1): m1 with, m0 without the run-time compiler
CGMOUNT=; [ -n "${CAFEGLSL_DIR:-}" ] && CGMOUNT="-v $CAFEGLSL_DIR:/opt/cafeglsl:ro"   # a local CafeGLSL over the image's
# the launcher shows the commit: short hash of HEAD, "-dirty" when tracked files differ from it
COMMIT=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
[ -n "$(git status --porcelain --untracked-files=no 2>/dev/null)" ] && COMMIT=$COMMIT-dirty
mkdir -p wiiu/build
docker $CTX_ARG run --rm -v "$PWD":/src $CGMOUNT -w /src/wiiu/player --entrypoint sh "${KRONOS_IMAGE:-kronos-wiiu}" -c "
  set -e
  make wiiu CORE_A=$CORE GXCORE_A=$GXA OUT=/src/wiiu/build/player COMMIT=$COMMIT $* > /src/wiiu/build/player-wiiu.log 2>&1 || { grep -E 'error|Error|undefined|warning' /src/wiiu/build/player-wiiu.log | head -40; exit 1; }
  grep -E 'warning' /src/wiiu/build/player-wiiu.log | head -20
  ls -la /src/wiiu/build/player /src/wiiu/build/player/content | grep -v obj"
