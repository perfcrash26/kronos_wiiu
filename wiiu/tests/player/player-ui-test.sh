#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING)
# player-ui-test.sh [update]: the player's screens on x86 (README.md here), in Docker (image kronos-wiiu; CTX=<context>
# for another Docker host). Builds player_ui_test from wiiu/player (splash.c, load_screen.c, ui/ui.c) with gcc, runs
# it, compares its screens with ref/*.png (compare.py). update: the screens become ref/*.png (look at them first).
# Screens and diffs: wiiu/build/player-ui (PLAYERUI_OUT). Last line: PLAYER-UI summary ... result=pass|fail.
set -uo pipefail
cd "$(dirname "$0")/../../.."
OUT=${PLAYERUI_OUT:-$PWD/wiiu/build/player-ui}
MODE=${1:-check}
CTX_ARG=${CTX:+--context $CTX}
rm -rf "$OUT" && mkdir -p "$OUT"
echo "player-ui-test: $MODE in Docker${CTX:+ ($CTX)} $(date +%T)" >&2
tar -cf - wiiu/player wiiu/common/log_wiiu.h wiiu/common/pads_wiiu.h wiiu/tests/player |
docker $CTX_ARG run --rm -i --platform linux/amd64 --entrypoint sh "${KRONOS_IMAGE:-kronos-wiiu}" -c "
  mkdir -p /t/out && cd /t && tar -xf - || exit 9
  {
    gcc -std=gnu99 -O1 -Wall -Werror -DKR_RELEASE=1 -Iwiiu/player -Iwiiu/common \
        wiiu/tests/player/player_ui_test.c wiiu/player/splash.c wiiu/player/load_screen.c wiiu/player/ui/ui.c \
        -o /t/player_ui_test && echo PLAYERUI build ok || echo 'PLAYERUI FAIL build'
    [ -x /t/player_ui_test ] && { /t/player_ui_test /t/out; echo PLAYERUI test_exit=\$?; }
    python3 wiiu/tests/player/compare.py /t/out wiiu/tests/player/ref $MODE; echo PLAYERUI compare_exit=\$?
  } > /t/out/log.txt 2>&1
  tar -C /t/out -cf - .
" | tar -C "$OUT" -xf -
cat "$OUT/log.txt" 2>/dev/null
if [ "$MODE" = update ]; then
  mkdir -p wiiu/tests/player/ref && rm -f wiiu/tests/player/ref/*.png
  for f in "$OUT"/*.png; do case $f in *.diff.png) ;; *) cp "$f" wiiu/tests/player/ref/ ;; esac; done
  echo "player-ui-test: references written to wiiu/tests/player/ref ($(ls wiiu/tests/player/ref | wc -l | tr -d ' ') screens)"
fi
fails=$(grep -c '^PLAYERUI FAIL' "$OUT/log.txt" 2>/dev/null); fails=${fails:-1}
grep -q '^PLAYERUI build ok' "$OUT/log.txt" 2>/dev/null || fails=$((fails + 1))
grep -q '^PLAYERUI test_exit=0' "$OUT/log.txt" 2>/dev/null || fails=$((fails + 1))
[ "$MODE" = update ] || grep -q '^PLAYERUI compare_exit=0' "$OUT/log.txt" 2>/dev/null || fails=$((fails + 1))
checks=$(grep -c '^PLAYERUI ok' "$OUT/log.txt" 2>/dev/null); checks=${checks:-0}
echo "PLAYER-UI summary ok=$checks fail=$fails out=$OUT result=$([ "$fails" = 0 ] && echo pass || echo fail)"
[ "$fails" = 0 ]
