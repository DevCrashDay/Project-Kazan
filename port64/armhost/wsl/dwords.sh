#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Dump words of libunity at a vaddr: dwords.sh <vaddr> [count]
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
N="${2:-4}"
"$B/llvm-objdump" -s -j .text --start-address="$1" \
    --stop-address=$(( $1 + 4 * N )) "$L" | tail -n +5
