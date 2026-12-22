#!/bin/bash
# Wii U port of Kronos: the krppc unit tests (wiiu/tests/krppc, README.md there) in Docker (image kronos-wiiu).
# A long-lived container holds a copy of yabause/ and wiiu/ at /src, so the core library (a few minutes) is built once
# and later runs rebuild only what changed (sources are synced by content: an edited file gets a new time).
#   wiiu/tools/krppc-unit.sh [run] [runner args]   sync, make -C wiiu/tests/krppc, run (args: case list, -s seeds, ...)
#   wiiu/tools/krppc-unit.sh build                 sync and build only
#   wiiu/tools/krppc-unit.sh release [runner args] sync, build the release configuration (KR_MEASURE=0: no measurement, no
#                                                  register checker) in its own tree, run (default: H13) -> log-release.txt
#   wiiu/tools/krppc-unit.sh wiiu                  sync, build the Wii U runner (H7) -> $KRPPCU_WIIU_OUT/krppcu.wuhb
#   wiiu/tools/krppc-unit.sh sh '<command>'        a command in the container (cwd /src)
#   wiiu/tools/krppc-unit.sh rm                    remove the container
# Environment: CTX=<docker context> (default: the current one), KRPPCU_CT=<container> (default krppcu),
#   KRPPCU_OUT=<host dir for log.txt> (default wiiu/build/krppc-unit), KRPPCU_PATCH=<patch file>: applied in the
#   container after the sync, never to the host tree (planted faults; the next sync puts the file back),
#   KRONOS_IMAGE=<image> (default kronos-wiiu), KRPPCU_BIN=<runner> (default krppc_unit; krppc_unit_nolink: the
#   same with linking off). KRPPCU_TIMEOUT=<seconds>: the runner killed after that (exit 124).
#   KRPPCU_JOBS=<n>: make -j (default: the host's CPUs; small hosts run out of memory on the core).
#   KRPPCU_WIIU_OUT=<host dir> (default wiiu/build/krppcu-wiiu), KRPPCU_BUILD_ID=<tag> (default dev): the Wii U test app.
#   Exit status: the runner's (failed cases), or 2 on a build error.
set -eEuo pipefail
trap 'echo "krppc-unit: ERROR line $LINENO: $BASH_COMMAND" >&2' ERR
cd "$(dirname "$0")/../.."
ROOT=$PWD
D="docker ${CTX:+--context $CTX}"
CT=${KRPPCU_CT:-krppcu}
IMG=${KRONOS_IMAGE:-kronos-wiiu}
OUT=${KRPPCU_OUT:-$ROOT/wiiu/build/krppc-unit}
BIN=${KRPPCU_BIN:-krppc_unit}
WOUT=${KRPPCU_WIIU_OUT:-$ROOT/wiiu/build/krppcu-wiiu}
BID=${KRPPCU_BUILD_ID:-dev}
CMD=${1:-run}
case $CMD in run|build|release|wiiu|sh|rm) shift || true ;; *) CMD=run ;; esac

ensure() {
  if ! $D inspect "$CT" >/dev/null 2>&1; then
    echo "krppc-unit: create container $CT (${CTX:-current context}, $IMG)"
    $D run -d --platform linux/amd64 --name "$CT" --entrypoint sleep "$IMG" infinity >/dev/null
  fi
  $D start "$CT" >/dev/null
}

sync() {
  echo "krppc-unit: sync $(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo tree)$(git -C "$ROOT" diff --quiet 2>/dev/null || echo +dirty) -> $CT:/src $(date +%T)"
  tar -C "$ROOT" --exclude .git --exclude wiiu/build --exclude '*.o' --exclude '*.a' --exclude '*.so' \
      --exclude '*.d' --exclude yabause/src/android -cf - yabause wiiu |
    $D exec -i "$CT" sh -c 'rm -rf /stage && mkdir -p /stage /src && tar -C /stage -xf - &&
      rsync -rlc --no-times --delete --exclude "*.o" --exclude "*.a" --exclude "*.so" --exclude "*.d" \
        --exclude /wiiu/build --exclude "/yabause/src/core/m68k/musashi/m68kop*" \
        --exclude /yabause/src/core/m68k/musashi/m68kmake \
        /stage/ /src/ && rm -rf /stage'
  if [ -n "${KRPPCU_PATCH:-}" ]; then
    echo "krppc-unit: apply $(basename "$KRPPCU_PATCH") in the container only"
    $D exec -i -w /src "$CT" patch -p1 --no-backup-if-mismatch < "$KRPPCU_PATCH"
  fi
}

build() {
  echo "krppc-unit: make -C wiiu/tests/krppc $(date +%T)"
  if ! $D exec -w /src "$CT" sh -c 'make -C wiiu/tests/krppc -j'"${KRPPCU_JOBS:-\$(nproc)}"' > /src/wiiu/build/krppc-make.log 2>&1 ||
         { mkdir -p /src/wiiu/build; grep -E "error|Error|undefined" /src/wiiu/build/krppc-make.log | head -40; exit 1; }'; then
    echo "krppc-unit: BUILD FAILED (container log /src/wiiu/build/krppc-make.log)"
    exit 2
  fi
  echo "krppc-unit: built $(date +%T)"
}

# the Wii U runner (H7): the platform=wiiu core in its own tree (/wiiu-tree: the objects sit next to the sources), then
# make wiiu; the .wuhb (and .elf, for addresses) copied to $WOUT
wiiu_build() {
  echo "krppc-unit: Wii U core + runner (build $BID) $(date +%T)"
  if ! $D exec -w /src "$CT" sh -c "mkdir -p /wiiu-tree && rsync -rlc --no-times --delete --exclude '*.o' --exclude '*.a' \
         --exclude '*.d' --exclude /wiiu/build --exclude '/yabause/src/core/m68k/musashi/m68kop*' \
         --exclude /yabause/src/core/m68k/musashi/m68kmake /src/ /wiiu-tree/ &&
       cd /wiiu-tree/yabause/src/libretro && { [ -f ../core/m68k/musashi/m68kopnz.c ] || make CC=gcc platform=unix generate-files > /dev/null; } &&
       make -C /wiiu-tree/yabause/src/libretro -j\$(nproc) platform=wiiu > /src/wiiu/build/krppcu-wiiu-core.log 2>&1 &&
       make -C /wiiu-tree/wiiu/tests/krppc wiiu -j\$(nproc) BUILD_ID=$BID OUT=/wiiu-tree/wiiu/build/krppc \
         CORE_A_WIIU=/wiiu-tree/yabause/src/libretro/kronos_libretro_wiiu.a > /src/wiiu/build/krppcu-wiiu.log 2>&1 ||
       { grep -hE 'error|Error|undefined' /src/wiiu/build/krppcu-wiiu-core.log /src/wiiu/build/krppcu-wiiu.log | head -40; exit 1; }"; then
    echo "krppc-unit: WII U BUILD FAILED (container logs /src/wiiu/build/krppcu-wiiu*.log)"
    exit 2
  fi
  mkdir -p "$WOUT"
  for f in krppcu.wuhb krppcu.elf; do $D cp "$CT:/wiiu-tree/wiiu/build/krppc/wiiu/$f" "$WOUT/$f"; done
  echo "krppc-unit: built $WOUT/krppcu.wuhb ($(md5 -q "$WOUT/krppcu.wuhb" 2>/dev/null || md5sum "$WOUT/krppcu.wuhb" | cut -d' ' -f1)) $(date +%T)"
}

# the release configuration on x86: its own tree /rel-tree
release_run() {
  echo "krppc-unit: release (KR_MEASURE=0) core + runner $(date +%T)"
  if ! $D exec -w /src "$CT" sh -c "mkdir -p /rel-tree && rsync -rlc --no-times --delete --exclude '*.o' --exclude '*.a' \
         --exclude '*.d' --exclude /wiiu/build --exclude '/yabause/src/core/m68k/musashi/m68kop*' \
         --exclude /yabause/src/core/m68k/musashi/m68kmake /src/ /rel-tree/ &&
       make -C /rel-tree/wiiu/tests/krppc -j\$(nproc) MEASURE=0 > /src/wiiu/build/krppc-release.log 2>&1 ||
       { grep -hE 'error|Error|undefined' /src/wiiu/build/krppc-release.log | head -40; exit 1; }"; then
    echo "krppc-unit: RELEASE BUILD FAILED (container log /src/wiiu/build/krppc-release.log)"
    exit 2
  fi
  mkdir -p "$OUT"
  [ $# -gt 0 ] || set -- H13
  echo "krppc-unit: run release $BIN $* $(date +%T) -> $OUT/log-release.txt"
  local rc=0
  $D exec -w /rel-tree "$CT" wiiu/build/krppc/"$BIN" "$@" > "$OUT/log-release.txt" 2>&1 || rc=$?
  grep -E '^KRPPCU (case|summary)|^krppcu: FAIL' "$OUT/log-release.txt" || true
  echo "krppc-unit: exit $rc $(date +%T)"
  exit $rc
}

case $CMD in
rm) $D rm -f "$CT" >/dev/null && echo "krppc-unit: removed $CT"; exit 0 ;;
sh) ensure; $D exec -w /src "$CT" sh -c "$1"; exit $? ;;
esac
ensure
$D exec "$CT" mkdir -p /src/wiiu/build
sync
[ "$CMD" = wiiu ] && { wiiu_build; exit 0; }
[ "$CMD" = release ] && { release_run "$@"; }
build
[ "$CMD" = build ] && exit 0
mkdir -p "$OUT"
echo "krppc-unit: run $BIN $* $(date +%T) -> $OUT/log.txt"
set +e
$D exec -w /src "$CT" ${KRPPCU_TIMEOUT:+timeout $KRPPCU_TIMEOUT} wiiu/build/krppc/"$BIN" "$@" > "$OUT/log.txt" 2>&1
rc=$?
set -e
grep -E '^KRPPCU (case|summary)|^krppcu: FAIL' "$OUT/log.txt" || true
echo "krppc-unit: exit $rc $(date +%T)"
exit $rc
