#!/bin/bash
# Wii U port of Kronos: records the logs of the unit suite's own SH-2 programs (H16, wiiu/tests/krppc/krppcu_progs.c) again:
# after a change of a program, of the log format or of a device's behaviour. Writes wiiu/tests/krppc/play/<name>.krpl.
#   wiiu/tools/krppc-play-record.sh <kronos_bench_host> [name ...]      (default: every program)
# <kronos_bench_host>: the x86 bench of this tree (wiiu/build-core.sh x86 GX2=1, wiiu/build-bench.sh linux GX2=1).
# No game and no BIOS is there while it records: the ROM is 512 KB of zeros and the disc an image made here (a counter in
# every sector), and the log says so itself (KRPLAY bios=none). Every program is recorded on the recompiler, on the handlers
# and on the recompiler again: the three logs must be the same bytes. At the end the P3 cases run on the new logs: they compare
# each log's start with the program's image and look for the accesses it is for.
# Environment: CTX=<docker context>, KRONOS_IMAGE (default kronos-wiiu), and krppc-unit.sh's (KRPPCU_CT, ...).
#   KRPPC_REC_OUT=<host dir> keeps the bench's output (default wiiu/build/krppc-record)
set -eEuo pipefail
trap 'echo "krppc-play-record: ERROR line $LINENO: $BASH_COMMAND" >&2' ERR
cd "$(dirname "$0")/../.."
BIN=${1:?usage: krppc-play-record.sh <kronos_bench_host> [name ...]}; shift
D="docker ${CTX:+--context $CTX}"
OUT=${KRPPC_REC_OUT:-wiiu/build/krppc-record}
CT=krppc-record-$$
PLAY=wiiu/tests/krppc/play
mkdir -p "$OUT" $PLAY
rm -rf "$OUT/img" && mkdir "$OUT/img"
echo "krppc-play-record: images $(date +%T)"
wiiu/tools/krppc-unit.sh build
wiiu/tools/krppc-unit.sh sh 'rm -rf /tmp/krpg && mkdir /tmp/krpg && wiiu/build/krppc/krppc_unit -p /tmp/krpg'
$D cp "${KRPPCU_CT:-krppcu}:/tmp/krpg/." "$OUT/img"
trap '$D rm -f $CT >/dev/null 2>&1 || true' EXIT
$D create --platform linux/amd64 --name $CT -e NAMES="$*" --entrypoint bash "${KRONOS_IMAGE:-kronos-wiiu}" -c '
  set -e
  mkdir -p /b/games /b/system/kronos /b/saves /b/shots /b/states /out; cd /b; printf "hashevery=0\n" > config.txt
  head -c 524288 /dev/zero > system/kronos/saturn_bios.bin
  python3 -c "
import sys
for s in range(600):
    sys.stdout.buffer.write(b\"\".join(((s << 16 | i) & 0xFFFFFFFF).to_bytes(4, \"big\") for i in range(512)))" > games/own.bin
  printf "FILE \"own.bin\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n" > games/own.cue
  while read -r name keys; do
    case " $NAMES " in *" $name "*|"  ") ;; *) continue ;; esac
    for run in 1:12 2:10 3:12; do
      timeout 60 /in/kronos_bench_host /b label=$name-${run%:*} game=own.cue frames=12 timing=fast time=1000000000 kronos_sh2core=${run#*:} \
        prog=/in/img/$name.krpg play=w:/out/$name.${run%:*} $keys > /out/$name-${run%:*}.txt 2>&1 </dev/null || echo "$name run $run: exit $?"
      grep -hoE "KRPLAY .*|ERROR .*" /out/$name-${run%:*}.txt || true
    done
  done < /in/img/list' >/dev/null
rm -rf "$OUT/in" && mkdir "$OUT/in" && cp "$BIN" "$OUT/in/kronos_bench_host" && cp -R "$OUT/img" "$OUT/in/img"
$D cp "$OUT/in" $CT:/in
echo "krppc-play-record: record $(date +%T)"
$D start -a $CT | tee "$OUT/record.txt"
rm -rf "$OUT/out" && $D cp $CT:/out "$OUT/out"
bad=0; n=0
while read -r name _; do
  case " $* " in *" $name "*|"  ") ;; *) continue ;; esac
  o=$OUT/out/$name; n=$((n + 1))
  if [ "$(grep -c "KRPLAY $name-. result=written .* stop=program bios=none" "$OUT/record.txt")" != 3 ]; then
    echo "krppc-play-record: $name: not recorded (see $OUT/out/$name-1.txt)"; bad=1; continue
  fi
  cmp "$o.1" "$o.2" && cmp "$o.1" "$o.3" || { echo "krppc-play-record: $name: the recordings differ"; bad=1; continue; }
  [ "$(wc -c < "$o.1")" -lt 65536 ] || { echo "krppc-play-record: $name: 64 KB or more"; bad=1; continue; }
  cmp -s "$o.1" "$PLAY/$name.krpl" && s=same || s=new
  cp "$o.1" "$PLAY/$name.krpl"
  echo "krppc-play-record: $name $(wc -c < "$o.1" | tr -d ' ') bytes, three recordings equal, $s"
done < "$OUT/img/list"
[ $n -gt 0 ] || { echo "krppc-play-record: no such program"; exit 1; }
[ $bad = 0 ] || exit 1
echo "krppc-play-record: the P3 cases on the logs $(date +%T)"
wiiu/tools/krppc-unit.sh run "$(sed -n 's/^KRPPC_CASE(\(P3[a-z]*\),.*/\1/p' wiiu/tests/krppc/krppcu_cases.h | paste -sd, -)"
