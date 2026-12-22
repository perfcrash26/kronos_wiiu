#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# krppc-codegen-golden.sh: H13 on the game states (wiiu/tests/krppc/README.md; the fuzzer / sweep part is the unit
# case H13). An x86 kronos_bench_host (wiiu/build-core.sh x86 GX2=1 + wiiu/build-bench.sh linux GX2=1) runs the three
# measurement scenes (NiGHTS nights_fx, Sonic R sonicr_dx, MSHvSF mshvsf_x; the measurement's scheduler keys) on core 12 with
# probe=1 jitdump=1: every distinct compiled block image (owner, SH-2 words, PowerPC words, tag, kind, instruction
# index per word, and the simulator's counts). Per game it keeps
#   words_<g>.txt   the images without the counts (the codegen golden: the PowerPC words and their meta)
#   jit_<g>.txt     the whole dump (the counts too: the simulator counters)
# and compares the md5 of each words file with the golden (default wiiu/tests/krppc/h13_games_f4l1_f5.txt; checked in;
# the dumps are too big for git: keep a reference run's directory and give it as KRCG_REF to see the first differing
# image).
#   wiiu/tools/krppc-codegen-golden.sh <kronos_bench_host> [name]
# Environment:
#   CTX=<docker context>   the Docker host (default: the current one); image KRONOS_IMAGE (default kronos-wiiu)
#   KRCG_DATA_VOL          volume with system/kronos/saturn_bios.bin and states/{nights_fx,sonicr_dx,mshvsf_x,
#                          mshvsf_x.cart} (default kronos-krm-data); KRCG_GAMES_VOL the games (default kronos-games)
#   KRCG_FRAMES            frames per run (default 660, as the measurement; the golden is for 660)
#   KRCG_OUT               results (default wiiu/build/krppc-codegen/<name>)
#   KRCG_REF=<dir>         a reference run's KRCG_OUT: on a mismatch, the first differing line of each words file
#   KRCG_WRITE=1           write the golden file (KRCG_GOLD) from this run (after a reviewed codegen change)
#   KRCG_KEYS="<k=v ...>"  more bench keys for every run (with the matching KRCG_GOLD, below)
#   KRCG_GOLD=<file>       the golden file (default wiiu/tests/krppc/h13_games_f4l1_f5.txt); KRCG_GOLDEN is the same.
#                          Goldens by KRCG_KEYS: none (defaults f4l=1 f5=1) h13_games_f4l1_f5.txt; "f5=0" h13_games.txt;
#                          "f4l=0" h13_games_f5.txt; "f4l=0 f5=0" h13_games_f4l0.txt (neither). f5=1: the same code placed
#                          elsewhere (fewer compiles, other pool slots and code-area offsets)
# Exit status 0 when every game's words md5 is the golden one. Also prints the md5 of each whole dump (counts).
set -uo pipefail
trap 'echo "krppc-codegen-golden: ERROR line $LINENO: $BASH_COMMAND" >&2' ERR
BIN=${1:?usage: krppc-codegen-golden.sh <kronos_bench_host> [name]}
N=${2:-$(date +%Y%m%d-%H%M%S)}
cd "$(dirname "$0")/../.."
ROOT=$PWD
D="docker ${CTX:+--context $CTX}"
IMG=${KRONOS_IMAGE:-kronos-wiiu}
VOL=${KRCG_DATA_VOL:-kronos-krm-data}
GAMES=${KRCG_GAMES_VOL:-kronos-games}
FR=${KRCG_FRAMES:-660}
RD=${KRCG_OUT:-$ROOT/wiiu/build/krppc-codegen/$N}
GOLD=${KRCG_GOLD:-${KRCG_GOLDEN:-$ROOT/wiiu/tests/krppc/h13_games_f4l1_f5.txt}}
rm -rf "$RD"; mkdir -p "$RD"
$D run --rm --platform linux/amd64 -v $VOL:/data --entrypoint sh $IMG -c 'test -f /data/ok' 2>/dev/null ||
  { echo "krppc-codegen-golden: volume $VOL has no data (BIOS + the measurement states)"; exit 2; }

# the measurement runs (the measurement's "<g>-sim" runs): scene keys from wiiu/bench/scenes.txt, scheduler 2 with the
# watch pages of the measurement runs
NW=s06020400,s06091600,s06091700,s060d0f00,s060d1300,s060d1400,s060d1600,s060d3600,s060e9000,s060e9100,s060e9200,s060fe300,s060fe400,s060ffc00,s060ffe00,s060fff00
SW=s0600b400,s0600b500,s0600b700,s0600b900,s0600bb00,s0600bd00,s0600be00,s0600c200,s0600c300,s0600c900
MW=s06010400,s06012b00,s06017a00
echo "krppc-codegen-golden: $N on ${CTX:-current context}, $FR frames $(date +%T)"
pids=
for g in nights sonicr msh; do
  keys=$(grep "^$g x86 " "$ROOT/wiiu/bench/scenes.txt" | cut -d' ' -f3-)
  case $g in nights) w=$NW q=512 ;; sonicr) w=$SW q=512 ;; msh) w=$MW q=128 ;; esac
  mkdir -p "$RD/$g"
  echo "$g-sim $keys sched=2 q=$q wonce=1 watch=$w frames=$FR profstart=60 kronos_sh2core=12 probe=1 jitdump=1${KRCG_KEYS:+ $KRCG_KEYS}" > "$RD/$g/runs.txt"
  printf 'hashevery=300\nrunsperlaunch=1\n' > "$RD/$g/config.txt"
  (
    C=krcg-$N-$g
    $D rm -f $C >/dev/null 2>&1 || true
    $D create --platform linux/amd64 --cpus 1 --name $C -v $VOL:/data:ro -v $GAMES:/games:ro --entrypoint sh $IMG -c '
      mkdir -p /b && cd /b && ln -s /games games && ln -s /data/system system && cp -r /data/states states
      cp /in/runs.txt /in/config.txt /b/
      for k in $(seq 1 16); do
        /in/kronos_bench_host /b > /b/launch.txt 2>&1; echo "LAUNCH_EXIT $k rc=$?" >> /b/launch.txt
        cat /b/launch.txt >> /b/log.txt
        grep -q BATTERY_NEXT /b/launch.txt || break
      done
      mkdir -p /b/out && cp /b/log.txt /b/out/
      f=$(ls /b/jit_*.txt 2>/dev/null | head -1)
      if [ -n "$f" ]; then
        cp "$f" /b/out/jit.txt
        awk "/^[IJ] /{print; next} {print \$1, \$2, \$3, \$4}" "$f" > /b/out/words.txt
        md5sum /b/out/words.txt /b/out/jit.txt | sed "s| /b/out/| |" > /b/out/md5.txt
        echo "images $(grep -c "^I " /b/out/words.txt) words $(grep -vc "^[IJ] " /b/out/words.txt)" >> /b/out/md5.txt
      fi; true' > /dev/null
    T=$(mktemp -d); cp "$BIN" $T/kronos_bench_host; cp "$RD/$g/runs.txt" "$RD/$g/config.txt" $T/
    $D cp $T $C:/in; rm -rf $T
    $D start -a $C > /dev/null 2>&1
    $D cp $C:/b/out/. "$RD/$g/"
    $D rm -f $C > /dev/null
    [ -f "$RD/$g/jit.txt" ] && mv "$RD/$g/jit.txt" "$RD/jit_$g.txt"
    [ -f "$RD/$g/words.txt" ] && mv "$RD/$g/words.txt" "$RD/words_$g.txt"
    echo "krppc-codegen-golden: $g done $(date +%T)"
  ) &
  pids="$pids $!"
done
wait $pids
grep -a -E "ERROR|STALL" "$RD"/*/log.txt | head -5 || true

bad=0
: > "$RD/summary.txt"
for g in nights sonicr msh; do
  if [ ! -f "$RD/$g/md5.txt" ]; then echo "krppc-codegen-golden: $g: no dump"; bad=1; continue; fi
  wm=$(awk '$2 == "words.txt" {print $1}' "$RD/$g/md5.txt")
  jm=$(awk '$2 == "jit.txt" {print $1}' "$RD/$g/md5.txt")
  cnt=$(grep '^images' "$RD/$g/md5.txt")
  hash=$(grep -a "RESULT " "$RD/$g/log.txt" | grep -v SUMMARY | sed 's/^.*RESULT /RESULT /' | awk '{print $5}' | head -1)
  echo "$g words=$wm dump=$jm $cnt $hash frames=$FR" >> "$RD/summary.txt"
  want=$([ -f "$GOLD" ] && awk -v g=$g '$1 == g {print $2}' "$GOLD" || true)
  if [ "${KRCG_WRITE:-0}" = 1 ]; then st=written
  elif [ "words=$wm" = "$want" ]; then st=same
  else
    st=DIFF; bad=1
    if [ -n "${KRCG_REF:-}" ] && [ -f "$KRCG_REF/words_$g.txt" ]; then
      l=$(cmp "$RD/words_$g.txt" "$KRCG_REF/words_$g.txt" 2>/dev/null | sed -n 's/.* line \([0-9]*\).*/\1/p')
      if [ -n "$l" ]; then
        img=$(head -n "$l" "$RD/words_$g.txt" | grep '^I ' | tail -1)
        echo "krppc-codegen-golden: $g first difference at line $l, image: $img"
        echo "  now: $(sed -n "${l}p" "$RD/words_$g.txt")"
        echo "  ref: $(sed -n "${l}p" "$KRCG_REF/words_$g.txt")"
      fi
    fi
  fi
  echo "krppc-codegen-golden: $g words=$wm ($st; golden ${want:-none}) dump=$jm $cnt $hash"
done
if [ "${KRCG_WRITE:-0}" = 1 ]; then
  { echo "# H13 codegen golden of the game states (wiiu/tools/krppc-codegen-golden.sh, $FR frames): game, md5 of the"
    echo "# words file (images without counts), md5 of the whole jitdump (simulator counts), images, words, audio hash"
    cat "$RD/summary.txt"; } > "$GOLD"
  echo "krppc-codegen-golden: wrote $GOLD"
fi
echo "krppc-codegen-golden: $([ $bad = 0 ] && echo "ALL SAME" || echo MISMATCH) $RD $(date +%T)"
exit $bad
