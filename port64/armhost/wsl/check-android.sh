#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Sanity-check the Android artifacts: architecture, dependencies, undefined syms.
set -u
NDK="$HOME/ndk/android-ndk-r27c"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
OUT=$KAZAN_ROOT/port64/armhost/prebuilt/android-arm64
echo "== libarmhost.so =="
"$TC/llvm-readelf" -d "$OUT/libarmhost.so" | grep -E 'NEEDED|SONAME'
echo "-- undefined symbols that bionic must provide --"
"$TC/llvm-nm" -D --undefined-only "$OUT/libarmhost.so" | awk '{print $2}' | sort | tr '\n' ' '
echo
echo "== libunicorn.so =="
"$TC/llvm-readelf" -d "$OUT/libunicorn.so" | grep -E 'NEEDED|SONAME'
