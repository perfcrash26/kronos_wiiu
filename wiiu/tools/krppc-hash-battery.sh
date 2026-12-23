#!/bin/bash
# Wii U port of Kronos: the whole-game hash battery of the recompiler on x86 (H11). An x86 kronos_bench_host
# (wiiu/build-core.sh x86 GX2=1 + wiiu/build-bench.sh linux GX2=1) runs 4 saved states x 2 schedulers (sched 0, and
# sched=1 q=32) x 3 cores (10: the block cache's handlers; 12: krppc in the PowerPC simulator; 12 hot=1: the same with
# the counters on), 1200 frames each, present=0; every run's audio hash (and memory sum) must be the expected one, the
# same for all cores.
#   wiiu/tools/krppc-hash-battery.sh <kronos_bench_host> [name]
# Environment:
#   CTX=<docker context>          the Docker host (default: the current one); image KRONOS_IMAGE (default kronos-wiiu)
#   KRBAT_BIOS=<saturn bios .bin> KRBAT_STATES=<dir with nights_x contra_x sonicr_x mshvsf_x mshvsf_x.cart>
#                                 copied once into the volume KRBAT_DATA_VOL (default krbat-data) on that host
#   KRBAT_GAMES_VOL=<volume>      the games (nights.cue, contra.cue, sonicr.cue, mshvsf.cue + tracks), read-only
#                                 (default kronos-games)
#   KRBAT_OUT=<dir>               results (default wiiu/build/krppc-battery/<name>): log.txt, results.txt
#   KRBAT_JIT_KEYS=<keys>         added to the core-12 runs (a recompiler option such as f5=1: hashes must not change)
#   KRBAT_KEYS=<keys>             added to every run (cores 10 and 12; e.g. scudsp=0): hashes must not change
# Exit status 0 when every hash is the expected one.
set -uo pipefail
trap 'echo "krppc-hash-battery: ERROR line $LINENO: $BASH_COMMAND" >&2' ERR
BIN=${1:?usage: krppc-hash-battery.sh <kronos_bench_host> [name]}
N=${2:-$(date +%Y%m%d-%H%M%S)}
cd "$(dirname "$0")/../.."
D="docker ${CTX:+--context $CTX}"
IMG=${KRONOS_IMAGE:-kronos-wiiu}
VOL=${KRBAT_DATA_VOL:-krbat-data}
GAMES=${KRBAT_GAMES_VOL:-kronos-games}
RD=${KRBAT_OUT:-$PWD/wiiu/build/krppc-battery/$N}
JX=${KRBAT_JIT_KEYS:-}   # keys added to the core-12 runs only (e.g. f5=1); the expected hashes stay the same
AX=${KRBAT_KEYS:-}       # keys added to every run (a core option such as scudsp=0: hashes must not change)

# expected hashes (s12 7bfd82828; identical for cores 10 and 12, both schedulers)
expect() {
  case $1 in nights*) echo "ahash=64c8a987 msum=769a249f" ;; contra*) echo "ahash=4c6237dd" ;;
    sonicr*) echo "ahash=3f699d94" ;; msh*) echo "ahash=d1988471 msum=568862c5" ;; *) echo XX ;; esac
}

rm -rf "$RD"; mkdir -p "$RD"
if ! $D run --rm --platform linux/amd64 -v $VOL:/data --entrypoint sh $IMG -c 'test -f /data/ok' 2>/dev/null; then
  : "${KRBAT_BIOS:?the data volume $VOL is empty: set KRBAT_BIOS and KRBAT_STATES}" "${KRBAT_STATES:?}"
  echo "krppc-hash-battery: fill volume $VOL $(date +%T)"
  ST=$(mktemp -d)
  mkdir -p $ST/system/kronos $ST/states
  cp "$KRBAT_BIOS" $ST/system/kronos/saturn_bios.bin
  for f in nights_x contra_x sonicr_x mshvsf_x mshvsf_x.cart; do cp "$KRBAT_STATES/$f" $ST/states/; done
  tar -C $ST -cf - system states | $D run --rm -i --platform linux/amd64 -v $VOL:/data --entrypoint sh $IMG \
    -c 'tar -C /data -xf - && touch /data/ok'
  rm -rf $ST
fi

G_nights="game=nights.cue loadstate=nights_x"
G_contra="game=contra.cue loadstate=contra_x press=0:right:1200 press=0:b:1200"
G_sonicr="game=sonicr.cue loadstate=sonicr_x press=0:b:1200"
G_msh="game=mshvsf.cue loadstate=mshvsf_x kronos_addon_cartridge=4M_extended_ram"
: > "$RD/runs.txt"
for g in nights contra sonicr msh; do
  v=G_$g; keys=${!v}
  for s in "s0:" "s1:sched=1 q=32"; do
    sn=${s%%:*}; sk=${s#*:}
    echo "$g-$sn-c10 $keys frames=1200 kronos_sh2core=10 $sk $AX" >> "$RD/runs.txt"
    echo "$g-$sn-c12 $keys frames=1200 kronos_sh2core=12 $sk $JX $AX" >> "$RD/runs.txt"
    echo "$g-$sn-c12hot $keys frames=1200 kronos_sh2core=12 $sk hot=1 profstart=0 $JX $AX" >> "$RD/runs.txt"
  done
done
printf 'hashevery=300\nrunsperlaunch=1\n' > "$RD/config.txt"
echo "krppc-hash-battery: $N on ${CTX:-current context}: $(wc -l < "$RD/runs.txt" | tr -d ' ') runs $(date +%T)"
C=krbat-$N
$D rm -f $C >/dev/null 2>&1 || true
$D create --platform linux/amd64 --cpus 1 --name $C -v $VOL:/data:ro -v $GAMES:/games:ro --entrypoint sh $IMG -c '
  mkdir -p /b && cd /b && ln -s /games games && ln -s /data/system system && cp -r /data/states states
  cp /in/runs.txt /in/config.txt /b/
  for k in $(seq 1 64); do
    /in/kronos_bench_host /b > /b/launch.txt 2>&1; echo "LAUNCH_EXIT $k rc=$?" >> /b/launch.txt
    cat /b/launch.txt >> /b/log.txt
    grep "RESULT " /b/launch.txt | grep -v SUMMARY | sed "s/^.*RESULT /RESULT /" | cut -c1-120
    grep -q BATTERY_NEXT /b/launch.txt || break
  done' > /dev/null
T=$(mktemp -d); cp "$BIN" $T/kronos_bench_host; cp "$RD/runs.txt" "$RD/config.txt" $T/
$D cp $T $C:/in; rm -rf $T
$D start -a $C
$D cp $C:/b/log.txt "$RD/log.txt"
$D rm -f $C > /dev/null
grep -a "RESULT " "$RD/log.txt" | grep -v SUMMARY | sed 's/^.*RESULT /RESULT /' | awk '{print $2, $5, $6}' > "$RD/results.txt"
grep -a -E "ERROR|STALL" "$RD/log.txt" | head -5 || true
bad=0
while read -r r a m; do
  e=$(expect "$r")
  case "$a $m" in "$e"*) ;; *) echo "HASH BAD $r $a $m (want $e)"; bad=1 ;; esac
done < "$RD/results.txt"
n=$(wc -l < "$RD/results.txt" | tr -d ' ')
[ "$n" = 24 ] || { echo "krppc-hash-battery: $n of 24 runs reported"; bad=1; }
echo "krppc-hash-battery: $n runs, $([ $bad = 0 ] && echo ALL HASHES OK || echo HASH MISMATCH) $(date +%T)"
exit $bad
