#!/usr/bin/env bash
# Build the silent CRI stub for arm64-v8a into port64/scripts/natives/arm64-v8a.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
TC=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin
mkdir -p "$D/../natives/arm64-v8a"
"$TC/aarch64-linux-android21-clang" -shared -fPIC -O2 -Wall -Wl,-soname,libcri_ware_unity.so -llog \
  -o "$D/../natives/arm64-v8a/libcri_ware_unity.so" "$D/cri_stub.c"
"$TC/llvm-nm" -D --defined-only "$D/../natives/arm64-v8a/libcri_ware_unity.so" | grep -c " T "