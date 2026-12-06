#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build the runtime for Android x86_64, so it can run natively on an x86 emulator
# host and avoid the extra ARM-translation layer entirely.
set -eu
REPO=$KAZAN_ROOT
SRC="$REPO/port64/armhost/host/src"
APK="$REPO/port64/armhost/apk"
NDK="$HOME/ndk/android-ndk-r27c"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$TC/x86_64-linux-android21-clang"
UNI="$HOME/work/unicorn/build-android-x86_64"
OUT="$REPO/port64/armhost/prebuilt/android-x86_64"
mkdir -p "$OUT"

cp "$UNI/libunicorn.so" "$OUT/libunicorn.so"
"$TC/llvm-strip" --strip-unneeded "$OUT/libunicorn.so"

"$CC" -O2 -fPIC -shared \
  -I"$SRC" -I"$HOME/work/unicorn/include" \
  -o "$OUT/libarmhost.so" \
  "$SRC/emu.c" "$SRC/elf32.c" "$SRC/thunks.c" "$SRC/hostlibc.c" "$SRC/jni.c" \
  "$SRC/egl.c" "$SRC/gles_gen.c" "$SRC/android_ndk.c" "$SRC/alog.c" \
  "$APK/jni/armhost_jni.c" "$APK/jni/jnibridge.c" \
  "$OUT/libunicorn.so" \
  -llog -lm -lz -Wl,-soname,libarmhost.so

"$TC/llvm-readelf" -h "$OUT/libarmhost.so" | grep -E 'Machine|Class'
ls -l "$OUT"
echo "X86_RUNTIME_OK"
