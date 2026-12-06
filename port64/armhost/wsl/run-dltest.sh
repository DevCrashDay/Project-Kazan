#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build the 32-bit ARM guest test library and run it through the runtime.
set -eu
REPO=$KAZAN_ROOT
NDK="$HOME/ndk/android-ndk-r27c"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
SRC="$REPO/port64/armhost/host/src"
TEST="$REPO/port64/armhost/host/test"
GUEST="$REPO/port64/armhost/guesttest"
UNI="$HOME/work/unicorn/build-linux-x86_64"
OUT="$HOME/work/build"
mkdir -p "$OUT/guest"

# armeabi-v7a guest library
"$TC/armv7a-linux-androideabi21-clang" -shared -fPIC -O2 \
  -o "$OUT/guest/libdltest.so" "$GUEST/dltest.c" -Wl,-soname,libdltest.so
file "$OUT/guest/libdltest.so"

gcc -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
  -I"$SRC" -I"$HOME/work/unicorn/include" \
  -o "$OUT/dltest" \
  "$SRC/emu.c" "$SRC/elf32.c" "$SRC/thunks.c" "$SRC/hostlibc.c" "$SRC/jni.c" \
  "$TEST/dltest_main.c" \
  -L"$UNI" -lunicorn -lz -lm -Wl,-rpath,"$UNI"

cd "$REPO"
timeout 240 "$OUT/dltest" "$OUT/guest/libdltest.so" "${1:-my_game/lib/armeabi-v7a/libunity.so}" 2>&1
