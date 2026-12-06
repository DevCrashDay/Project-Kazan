#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# GOT relocations for the zlib imports of libunity (for the round-114 call sites).
B=~/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
"$B/llvm-readelf" -rW "$L" | grep 'JUMP_SLOT' | grep -Ei 'inflate|deflate' 
