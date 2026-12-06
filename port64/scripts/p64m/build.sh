#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# port64: build libp64m.so and a patched libunity.so into port64/scripts/natives/arm64-v8a.
set -euo pipefail
D=$KAZAN_ROOT/port64/scripts/p64m
OUT=$KAZAN_ROOT/port64/scripts/natives/arm64-v8a
UNITY="${1:-$KAZAN_ROOT/port64/unity/export4/New Unity Project/src/main/jniLibs/arm64-v8a/libunity.so}"
TC=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin
# link against a stub with soname libstdc++.so (the system library libunity used to need)
mkdir -p /tmp/p64stub; echo "" > /tmp/p64stub/s.c; "$TC/aarch64-linux-android21-clang" -shared -fPIC -nostdlib -Wl,-soname,libstdc++.so -o /tmp/p64stub/libstdc++.so /tmp/p64stub/s.c
"$TC/aarch64-linux-android21-clang" -O2 -fPIC -shared -Wno-everything -I"$D" \
  -Wl,-soname,libp64m.so -Wl,-z,max-page-size=16384 -o "$OUT/libp64m.so" "$D/p64m.c" -llog -Wl,--no-as-needed /tmp/p64stub/libstdc++.so -Wl,--as-needed
python3 "$D/patch-libunity.py" "$UNITY" "$OUT/libunity.so"
"$TC/llvm-readelf" -d "$OUT/libunity.so" | grep NEEDED
"$TC/llvm-readelf" -d "$OUT/libp64m.so" | grep NEEDED
"$TC/llvm-nm" -D --defined-only "$OUT/libp64m.so" | grep p64
"$TC/llvm-nm" -D --undefined-only "$OUT/libunity.so" | grep p64
