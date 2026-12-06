#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Compile and run the smoke test against the native Unicorn build.
set -eux
WORK="$HOME/work"
DIR="$WORK/unicorn"
cd "$WORK"
gcc -O2 -o smoke_unicorn \
  $KAZAN_ROOT/port64/armhost/wsl/smoke_unicorn.c \
  -I"$DIR/include" -L"$DIR/build-linux-x86_64" -lunicorn \
  -Wl,-rpath,"$DIR/build-linux-x86_64"
echo "== run =="
./smoke_unicorn
echo "SMOKE_EXIT=$?"
