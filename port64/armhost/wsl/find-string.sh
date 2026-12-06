#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Which library logs a given string?
set -u
DIR=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a
NEEDLE="${1:-Unable to find main}"
for f in "$DIR"/*.so; do
  if strings "$f" | grep -qF "$NEEDLE"; then
    echo "FOUND: $(basename "$f")"
    strings "$f" | grep -F "$NEEDLE" | head -3
  fi
done
