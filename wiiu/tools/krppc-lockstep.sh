#!/bin/bash
# Wii U port of Kronos: the recompiler in lockstep with the interpreter on real game states (H6, wiiu/measure/krlock.h).
# For each state two kronos_bench_host processes run the same frames from the same saved state: core 12 (krppc in the
# PowerPC simulator) writes the CPU state at every dispatcher entry into a FIFO, core 10 (the interpreter's handlers)
# compares it at the same slice, cycle and PC, and stops at the first difference: both states field by field and the
# words of the block that made it. links=0 (default): every block by itself; links=1: chains of linked blocks.
#   wiiu/tools/krppc-lockstep.sh <kronos_bench_host> [name]
# Environment: CTX, KRONOS_IMAGE, KRBAT_DATA_VOL, KRBAT_GAMES_VOL as krppc-hash-battery.sh (whose data volume must be
#   filled: run it once); KRLOCK_STATES (default "nights contra sonicr msh"), KRLOCK_FRAMES (default 120),
#   KRLOCK_LINKS (default "0 1"), KRLOCK_OUT=<dir> (default wiiu/build/krppc-lockstep/<name>).
#   KRLOCK_JIT_KEYS=<keys>: added to the core-12 side (a recompiler option such as f5=1).
# Output: a "KRLOCK-RUN <state> links=<l> ... result=equal|DIFF|ERROR" line per pair; exit status 0 when all are equal.
set -uo pipefail
trap 'echo "krppc-lockstep: ERROR line $LINENO: $BASH_COMMAND" >&2' ERR
BIN=${1:?usage: krppc-lockstep.sh <kronos_bench_host> [name]}
N=${2:-$(date +%Y%m%d-%H%M%S)}
cd "$(dirname "$0")/../.."
D="docker ${CTX:+--context $CTX}"
IMG=${KRONOS_IMAGE:-kronos-wiiu}
VOL=${KRBAT_DATA_VOL:-krbat-data}
GAMES=${KRBAT_GAMES_VOL:-kronos-games}
RD=${KRLOCK_OUT:-$PWD/wiiu/build/krppc-lockstep/$N}
FR=${KRLOCK_FRAMES:-120}
JX=${KRLOCK_JIT_KEYS:-}   # keys added to the core-12 side (e.g. f5=1)
rm -rf "$RD"; mkdir -p "$RD"
G_nights="game=nights.cue loadstate=nights_x"
G_contra="game=contra.cue loadstate=contra_x press=0:right:1200 press=0:b:1200"
G_sonicr="game=sonicr.cue loadstate=sonicr_x press=0:b:1200"
G_msh="game=mshvsf.cue loadstate=mshvsf_x kronos_addon_cartridge=4M_extended_ram"
C=krlock-$N
$D rm -f "$C" > /dev/null 2>&1 || true
$D run -d --platform linux/amd64 --name "$C" -v "$VOL":/data:ro -v "$GAMES":/games:ro --entrypoint sleep "$IMG" infinity > /dev/null || exit 2
T=$(mktemp -d); cp "$BIN" "$T/kronos_bench_host"; $D cp "$T" "$C:/in" > /dev/null; rm -rf "$T"
bad=0
for g in ${KRLOCK_STATES:-nights contra sonicr msh}; do
  v=G_$g; keys=${!v}
  for l in ${KRLOCK_LINKS:-0 1}; do
    [ "$l" = 1 ] && w=W || w=w
    t0=$(date +%s)
    $D exec "$C" sh -c '
      rm -rf /w /r /fifo; mkfifo /fifo
      for d in w r; do
        mkdir -p /$d && cd /$d && ln -s /games games && ln -s /data/system system && cp -r /data/states states
        printf "hashevery=300\nrunsperlaunch=1\nwatchdog=0\n" > config.txt
      done
      echo "jit '"$keys frames=$FR"' kronos_sh2core=12 '"$JX"' lockstep='$w':/fifo" > /w/runs.txt
      echo "ref '"$keys frames=$FR"' kronos_sh2core=10 lockstep=r:/fifo" > /r/runs.txt
      (/in/kronos_bench_host /w > /w/log.txt 2>&1; echo "EXIT $?" >> /w/log.txt) &
      timeout 3000 /in/kronos_bench_host /r > /r/log.txt 2>&1; echo "EXIT $?" >> /r/log.txt
      pkill kronos_bench || true; wait' > /dev/null 2>&1 || true
    $D cp "$C:/w/log.txt" "$RD/$g-l$l-jit.txt" > /dev/null; $D cp "$C:/r/log.txt" "$RD/$g-l$l-ref.txt" > /dev/null
    res=$(grep -a -o "KRLOCK .* reader result=.*" "$RD/$g-l$l-ref.txt" | head -1 | sed 's/.*reader //' || true)
    if grep -aq "first difference" "$RD/$g-l$l-ref.txt"; then
      bad=1
      echo "KRLOCK-RUN $g links=$l frames=$FR result=DIFF $(grep -a -A1 "first difference" "$RD/$g-l$l-ref.txt" | tail -1) ($RD/$g-l$l-ref.txt)"
    elif [ -z "$res" ]; then
      bad=1
      echo "KRLOCK-RUN $g links=$l frames=$FR result=ERROR (no result: $RD/$g-l$l-ref.txt)"
    else
      case $res in result=equal*) ;; *) bad=1 ;; esac
      echo "KRLOCK-RUN $g links=$l frames=$FR $res seconds=$(($(date +%s) - t0))"
    fi
  done
done
$D rm -f "$C" > /dev/null
echo "krppc-lockstep: $([ $bad = 0 ] && echo ALL EQUAL || echo FAILED) $(date +%T)"
exit $bad
