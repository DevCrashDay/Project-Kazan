#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Relocations of libunity near a vaddr (to identify a GOT slot's symbol).
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
"$B/llvm-readelf" -r "$L" | head -4
echo "--- matches for $1"
"$B/llvm-readelf" -r "$L" | grep -i "$1" || echo "(none)"
