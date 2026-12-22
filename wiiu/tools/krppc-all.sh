#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# krppc-all.sh: every test of the recompiler with one command and one result format (wiiu/tests/krppc/README.md).
#   wiiu/tools/krppc-all.sh <kronos_bench_host> [harness ...]
# <kronos_bench_host>: the x86 bench of the same tree (wiiu/build-core.sh x86 GX2=1 + wiiu/build-bench.sh linux GX2=1);
#   "-" when none of battery, lockstep, golden is asked for. Harnesses (default: all, in this order):
#   unit         the unit suite, blocks linked (krppc-unit.sh)
#   unit_nolink  the same, no links
#   coverage     H15: no line of the recompiler unreached without a reason (krppc-coverage.sh)
#   mutate       H10: every planted fault caught (krppc-mutate.sh; KRPPCU_MUT_FAST=1: by the named cases only)
#   golden       H13: the generated code is the checked-in golden (krppc-codegen-golden.sh; its unit half is in unit)
#   battery      H11: 24 whole-game hash runs (krppc-hash-battery.sh)
#   lockstep     H6: four games, recompiler against interpreter at every block (krppc-lockstep.sh)
#   player       the player's screens on x86 (wiiu/tests/player/player-ui-test.sh)
#   (H4 fuzzer, H14 interrupts, F2-F5 and the H6 unit case are cases of the unit suite.)
# Environment: CTX (Docker host of all), KRALL_BENCH_CTX (another host for golden, battery, lockstep), KRALL_OUT=<dir>
#   (default wiiu/build/krppc-all/<date>), and what each script takes (KRPPCU_CT, KRPPCU_JOBS, KRBAT_*, KRLOCK_*, KRCG_*).
# Output, one line a harness:  KRPPC-ALL <harness> result=pass|fail|missing seconds=<s> log=<file> <its own summary>
#   then                      KRPPC-ALL summary harnesses=<n> pass=<n> fail=<n> result=pass|fail   (exit status 0 / 1)
# A harness that cannot run here (no bench, a script not in this tree) is "missing" and the whole result is fail.
set -uo pipefail
BENCH=${1:?usage: krppc-all.sh <kronos_bench_host or -> [harness ...]}
shift
cd "$(dirname "$0")/../.."
T=$PWD/wiiu/tools
OUT=${KRALL_OUT:-$PWD/wiiu/build/krppc-all/$(date +%Y%m%d-%H%M%S)}
mkdir -p "$OUT"
BCTX=${KRALL_BENCH_CTX:-${CTX:-}}
[ $# -gt 0 ] || set -- unit unit_nolink coverage mutate golden battery lockstep player
pass=0 fail=0 n=0

# one <harness> <summary regex> <command ...>: the last matching line of its log is the detail
one() {
  local h=$1 re=$2 t0 rc=0 res detail
  shift 2
  t0=$(date +%s)
  echo "krppc-all: $h $(date +%T) -> $OUT/$h.txt"
  "$@" > "$OUT/$h.txt" 2>&1 || rc=$?
  res=pass; [ $rc = 0 ] || res=fail
  detail=$(grep -aE "$re" "$OUT/$h.txt" | tail -1 | tr -s ' ' | cut -c1-160)
  if [ -z "$detail" ]; then res=fail; detail="no summary line (exit $rc)"; fi
  if [ $res = pass ]; then pass=$((pass + 1)); else fail=$((fail + 1)); fi
  echo "KRPPC-ALL $h result=$res seconds=$(($(date +%s) - t0)) log=$OUT/$h.txt $detail"
}
missing() { fail=$((fail + 1)); echo "KRPPC-ALL $1 result=missing seconds=0 log=- $2"; }

for h in "$@"; do
  n=$((n + 1))
  case $h in golden|battery|lockstep) [ -x "$BENCH" ] || { missing "$h" "no kronos_bench_host"; continue; } ;; esac
  case $h in
  unit) one unit '^KRPPCU summary' env KRPPCU_OUT="$OUT/unit.d" "$T/krppc-unit.sh" run ;;
  unit_nolink) one unit_nolink '^KRPPCU summary' env KRPPCU_OUT="$OUT/unit_nolink.d" KRPPCU_BIN=krppc_unit_nolink "$T/krppc-unit.sh" run ;;
  coverage) one coverage '^KRCOV summary' env KRPPCU_OUT="$OUT/coverage.d" "$T/krppc-coverage.sh" ;;
  mutate) one mutate '^krppc-mutate: (all caught|FAILED|baseline .* fails)' "$T/krppc-mutate.sh" ;;
  golden)
    [ -x "$T/krppc-codegen-golden.sh" ] || { missing golden "wiiu/tools/krppc-codegen-golden.sh not in this tree"; continue; }
    one golden '^krppc-codegen-golden:' env CTX="$BCTX" KRCG_OUT="$OUT/golden.d" "$T/krppc-codegen-golden.sh" "$BENCH" all ;;
  battery) one battery '^krppc-hash-battery:' env CTX="$BCTX" KRBAT_OUT="$OUT/battery.d" "$T/krppc-hash-battery.sh" "$BENCH" all ;;
  lockstep) one lockstep '^krppc-lockstep:' env CTX="$BCTX" KRLOCK_OUT="$OUT/lockstep.d" "$T/krppc-lockstep.sh" "$BENCH" all ;;
  player)
    [ -x wiiu/tests/player/player-ui-test.sh ] || { missing player "wiiu/tests/player not in this tree"; continue; }
    one player '^PLAYER-UI summary' env PLAYERUI_OUT="$OUT/player.d" wiiu/tests/player/player-ui-test.sh ;;
  *) missing "$h" "no such harness" ;;
  esac
done
echo "KRPPC-ALL summary harnesses=$n pass=$pass fail=$fail result=$([ $fail = 0 ] && echo pass || echo fail)"
[ $fail = 0 ]
