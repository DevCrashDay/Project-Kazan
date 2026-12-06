#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Which symbol does a GOT slot in libunity resolve to?
# usage: got-what.sh <file-vaddr-of-the-got-slot>
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
echo "slot content:"
"$B/llvm-objdump" -s --start-address="$1" --stop-address="$(( $1 + 4 ))" "$L" | tail -2
echo "relocation at that address:"
"$B/llvm-objdump" -R "$L" | grep -i "$(printf '%08x' "$1")"
