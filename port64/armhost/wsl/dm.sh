#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Disassemble a slice of libmono: dm.sh <start-hex> <end-hex>
set -eu
B=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libmono.so
"$B/llvm-objdump" -d --start-address="$1" --stop-address="$2" "$L"
