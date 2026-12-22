#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# krppc-mutate.sh: the krppc unit suite against planted faults (wiiu/tests/krppc/mutations/*.patch, README.md).
# The suite must pass unpatched; then each patch is applied in the container only (krppc-unit.sh KRPPCU_PATCH) and
# the suite run: every case the patch's header names must fail (a failed result, or the runner crashing or timing
# out inside it). A fault no named case catches, a patch that no longer applies or builds: the script fails.
#   wiiu/tools/krppc-mutate.sh [patch ...]       (default: every patch in wiiu/tests/krppc/mutations)
# Patch header, first line: "# krppc-mutation: <fault> | expect: <case>[,<case>...] [| bin: <runner>]".
# A further field "| timeout: <s>" (instead of KRPPCU_TIMEOUT): a fault that makes its case run for ever.
# bin: coverage (expect: H15): the patch adds a line marked "planted" that no case runs; krppc-coverage.sh must name it.
# Environment: KRPPCU_MUT_FAST=1: each patch runs only the cases its header names (the baseline: the cases named by
#   the patches), not the whole suite; as krppc-unit.sh (CTX, KRPPCU_CT, KRONOS_IMAGE, KRPPCU_JOBS); KRPPCU_TIMEOUT (default 600 s a run).
# Output: a line per step and a table; log in wiiu/build/krppc-mutate/log.txt, each run's in <name>.txt.
set -eEuo pipefail
trap 'echo "krppc-mutate: ERROR line $LINENO: $BASH_COMMAND" >&2' ERR
cd "$(dirname "$0")/../.."
ROOT=$PWD
OUT=$ROOT/wiiu/build/krppc-mutate
UNIT=$ROOT/wiiu/tools/krppc-unit.sh
export KRPPCU_TIMEOUT=${KRPPCU_TIMEOUT:-600}
mkdir -p "$OUT"
exec > >(tee "$OUT/log.txt") 2>&1

if [ $# -gt 0 ]; then PATCHES=("$@"); else PATCHES=("$ROOT"/wiiu/tests/krppc/mutations/*.patch); fi

# run <name> <bin> [cases]: krppc-unit.sh with KRPPCU_PATCH (maybe empty); its output in $OUT/<name>.txt and the
# runner's log in $OUT/<name>.log; echoes the exit status (2: not applied or not built)
run() {
  local name=$1 bin=$2 rc=0
  shift 2
  KRPPCU_BIN=$bin KRPPCU_OUT="$OUT/$name.d" "$UNIT" run "$@" > "$OUT/$name.txt" 2>&1 || rc=$?
  cp "$OUT/$name.d/log.txt" "$OUT/$name.log" 2>/dev/null || true
  rm -rf "$OUT/$name.d"
  grep -q '^krppc-unit: built' "$OUT/$name.txt" || rc=2
  echo "$rc"
}

expects() { sed -n '1s/.*| *expect: *\([^|]*\).*/\1/p' "$1" | tr -d ' '; }
FAST=${KRPPCU_MUT_FAST:-0}
base=()
if [ "$FAST" = 1 ]; then
  base=("$(for p in "${PATCHES[@]}"; do grep -q '| *bin: *coverage' "$p" || expects "$p" | tr ',' '\n'; done | sort -u | paste -sd, -)")
fi

echo "krppc-mutate: baseline (no patch) $(date +%T)"
for bin in krppc_unit krppc_unit_nolink; do
  rc=$(KRPPCU_PATCH= run "baseline-$bin" "$bin" ${base[@]+"${base[@]}"})
  if [ "$rc" != 0 ]; then
    echo "krppc-mutate: baseline $bin fails (rc $rc, $OUT/baseline-$bin.txt): fix the suite first"
    exit 1
  fi
  echo "krppc-mutate: baseline $bin pass"
done

bad=0
TABLE="mutation|expect|caught by|result"
for p in "${PATCHES[@]}"; do
  name=$(basename "$p" .patch)
  head1=$(head -1 "$p")
  case $head1 in "# krppc-mutation:"*) ;; *) echo "krppc-mutate: $name: no header line"; bad=1; continue ;; esac
  expect=$(sed -n 's/.*| *expect: *\([^|]*\).*/\1/p' <<< "$head1" | tr -d ' ')
  bin=$(sed -n 's/.*| *bin: *\([^| ]*\).*/\1/p' <<< "$head1")
  bin=${bin:-krppc_unit}
  to=$(sed -n 's/.*| *timeout: *\([0-9]*\).*/\1/p' <<< "$head1")
  echo "krppc-mutate: $name ($bin, expect $expect) $(date +%T)"
  if [ "$bin" = coverage ]; then
    KRPPCU_PATCH=$p KRPPCU_OUT="$OUT/$name.d" "$ROOT/wiiu/tools/krppc-coverage.sh" > "$OUT/$name.txt" 2>&1 || true
    rm -rf "$OUT/$name.d"
    if grep -q '^KRCOV UNREACHED.*planted' "$OUT/$name.txt"; then
      echo "krppc-mutate: $name caught (unreached line reported)"
      TABLE+=$'\n'"$name|$expect|H15|caught"
    else
      echo "krppc-mutate: $name NOT CAUGHT ($OUT/$name.txt)"
      TABLE+=$'\n'"$name|$expect|none|NOT CAUGHT"
      bad=1
    fi
    continue
  fi
  only=()
  [ "$FAST" = 1 ] && only=("$expect")
  rc=$(KRPPCU_TIMEOUT=${to:-$KRPPCU_TIMEOUT} KRPPCU_PATCH=$p run "$name" "$bin" ${only[@]+"${only[@]}"})
  if [ "$rc" = 2 ]; then
    echo "krppc-mutate: $name: patch not applied or not built ($OUT/$name.txt)"
    TABLE+=$'\n'"$name|$expect|-|ERROR (apply/build)"
    bad=1
    continue
  fi
  failed=$({ grep -o '^KRPPCU case=[^ ]* .*result=fail' "$OUT/$name.log" 2>/dev/null || true; } | sed 's/^KRPPCU case=\([^ ]*\).*/\1/' |
           tr '\n' ',' | sed 's/,$//')
  missed=""
  IFS=, read -r -a want <<< "$expect"
  for c in "${want[@]}"; do
    if grep -q "^KRPPCU case=$c .*result=fail" "$OUT/$name.log" 2>/dev/null; then continue; fi
    if grep -q "^KRPPCU case=$c .*result=" "$OUT/$name.log" 2>/dev/null; then missed+="$c "; continue; fi
    # not reached: the runner crashed or timed out before it; the case alone
    rc1=$(KRPPCU_TIMEOUT=${to:-$KRPPCU_TIMEOUT} KRPPCU_PATCH=$p run "$name-$c" "$bin" "$c")
    if [ "$rc1" = 0 ]; then missed+="$c "; else failed+="${failed:+,}$c(rc$rc1)"; fi
  done
  if [ -n "$missed" ]; then
    echo "krppc-mutate: $name NOT CAUGHT by ${missed% } (failing: ${failed:-none})"
    TABLE+=$'\n'"$name|$expect|${failed:-none}|NOT CAUGHT"
    bad=1
  else
    echo "krppc-mutate: $name caught (failing: $failed)"
    TABLE+=$'\n'"$name|$expect|$failed|caught"
  fi
done

echo
column -t -s '|' <<< "$TABLE"
echo "krppc-mutate: $([ $bad = 0 ] && echo "all caught" || echo FAILED) $(date +%T)"
exit $bad
