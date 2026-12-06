#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Run bctest from the repo root.
#   $1 library path (default libBattleCore.so)
#   $2 "" | "trace" | "gdb"
set -u
cd $KAZAN_ROOT || exit 1
BIN="$HOME/work/build/bctest"
LIB="${1:-my_game/lib/armeabi-v7a/libBattleCore.so}"
MODE="${2:-}"
if [ "$MODE" = "gdb" ]; then
  timeout 240 gdb -batch \
    -ex 'set pagination off' \
    -ex run \
    -ex 'bt 14' \
    -ex 'info registers rsp rbp rip' \
    -ex 'x/8i $rip' \
    --args "$BIN" "$LIB" 2>&1
else
  timeout 240 "$BIN" "$LIB" "$MODE" 2>&1
  echo "EXIT=$?"
fi
