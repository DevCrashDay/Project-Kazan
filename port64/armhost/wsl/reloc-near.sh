#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Relocations of libunity whose offset contains a given hex fragment, so a GOT
# slot can be matched to its symbol even when the exact address is unknown.
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
"$B/llvm-readelf" -r "$L" | grep -i "$1" || echo "(no relocation matching $1)"
