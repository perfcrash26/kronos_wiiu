#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# krppc-coverage.sh: H15: which lines of the recompiler (wiiu/sh2_ppc: emitters, block cache, x86 host) the unit suite
# executes. The runner is linked with gcov builds of those files (make cov), runs the suite, and every line never
# executed must have a line with its reason in wiiu/tests/krppc/coverage-waivers.txt; else the script fails and prints
# it: a new emitter path needs a test (or a written reason).
#   wiiu/tools/krppc-coverage.sh [case list]      (a list: to look at some cases only; the waivers are for the suite)
# Environment: as krppc-unit.sh (CTX, KRPPCU_CT, KRONOS_IMAGE, KRPPCU_JOBS, KRPPCU_PATCH, KRPPCU_OUT: coverage.txt).
# Output: KRCOV lines (file totals, unreached lines, waivers that match nothing); exit status 1: unreached lines or
#   failed cases, 2: build error. At the end the check is run on one case's counts: it must find unreached lines.
set -eEuo pipefail
trap 'echo "krppc-coverage: ERROR line $LINENO: $BASH_COMMAND" >&2' ERR
cd "$(dirname "$0")/../.."
OUT=${KRPPCU_OUT:-$PWD/wiiu/build/krppc-unit}
UNIT=$PWD/wiiu/tools/krppc-unit.sh
FILES="krppc krppc_branch krppc_poll krppc_meas krppc_mem krppc_ops krppc_kind krppc_host_sim krblk krblk_pool krblk_revive krblk_notify"
COV=wiiu/build/krppc/cov
mkdir -p "$OUT"
"$UNIT" build | { grep -v '^krppc-unit: sync' || true; }
"$UNIT" sh "make -C wiiu/tests/krppc cov -j${KRPPCU_JOBS:-\$(nproc)} > wiiu/build/krppc-cov.log 2>&1 || { grep -E 'error|Error|undefined' wiiu/build/krppc-cov.log | head -20; exit 1; }" ||
  { echo "krppc-coverage: BUILD FAILED"; exit 2; }
check() { "$UNIT" sh "python3 wiiu/tools/krppc-coverage.py $COV wiiu/sh2_ppc wiiu/tests/krppc/coverage-waivers.txt $FILES"; }
echo "krppc-coverage: run ${1:-the suite} $(date +%T)"
rc=0
"$UNIT" sh "cd $COV && rm -f *.gcda && ./krppc_unit_cov ${1:-} > run.txt 2>&1; rc=\$?; grep -E '^KRPPCU summary|result=fail|CRASH' run.txt; exit \$rc" || rc=1
check > "$OUT/coverage.txt" || rc=1
cat "$OUT/coverage.txt"
"$UNIT" sh "cd $COV && rm -f *.gcda && ./krppc_unit_cov U1a -s 1 > /dev/null 2>&1" || rc=1
n=$({ check || true; } | grep -c '^KRCOV UNREACHED' || true)
if [ "$n" -gt 0 ]; then
  echo "krppc-coverage: selftest: one case alone leaves $n lines unreached, reported"
else
  echo "krppc-coverage: SELFTEST FAILED: one case alone has no unreached line"
  rc=1
fi
echo "krppc-coverage: $([ $rc = 0 ] && echo pass || echo FAILED) $(date +%T)"
exit $rc
