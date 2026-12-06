#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Repeat the engine lifecycle several times to check that guest threads start,
# block and shut down cleanly every time.
set -u
cd $KAZAN_ROOT || exit 1
BIN="$HOME/work/build/bctest"
LIB="game/decoded/tekken/lib/armeabi-v7a/libBattleCore.so"
FRAMES="${1:-600}"
RUNS="${2:-3}"
fails=0
for i in $(seq 1 "$RUNS"); do
  out=$(BC_FRAMES="$FRAMES" timeout 180 "$BIN" "$LIB" 2>&1)
  rc=$?
  tick=$(printf '%s\n' "$out" | grep -E 'Tick ' | head -1)
  del=$(printf '%s\n' "$out" | grep -E 'EngineDelete' | head -1)
  err=$(printf '%s\n' "$out" | grep -cE 'cpu error|unmapped|stopped')
  done_ok=$(printf '%s\n' "$out" | grep -c 'BCTEST_DONE')
  echo "run $i: rc=$rc errors=$err done=$done_ok"
  echo "  $tick"
  echo "  $del"
  if [ "$rc" -ne 0 ] || [ "$done_ok" -ne 1 ]; then
    fails=$((fails + 1))
    printf '%s\n' "$out" | tail -20
  fi
done
echo "failures: $fails / $RUNS"
