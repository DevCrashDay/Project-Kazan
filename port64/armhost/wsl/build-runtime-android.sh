#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Cross-compile the C runtime for Android arm64-v8a.
set -eu
REPO=$KAZAN_ROOT
SRC="$REPO/port64/armhost/host/src"
APK="$REPO/port64/armhost/apk"
NDK="$HOME/ndk/android-ndk-r27c"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$TC/aarch64-linux-android21-clang"
OUT="$REPO/port64/armhost/prebuilt/android-arm64"
mkdir -p "$OUT"

"$CC" -O2 -fPIC -shared \
  -I"$SRC" -I"$HOME/work/unicorn/include" -I"$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include" \
  -o "$OUT/libarmhost.so" \
  "$SRC/emu.c" "$SRC/elf32.c" "$SRC/thunks.c" "$SRC/hostlibc.c" "$SRC/jni.c" \
  "$SRC/egl.c" "$SRC/gles_gen.c" "$SRC/android_ndk.c" "$SRC/alog.c" \
  "$APK/jni/armhost_jni.c" \
  "$APK/jni/jnibridge.c" \
  "$OUT/libunicorn.so" \
  -llog -lm -lz -Wl,-soname,libarmhost.so

"$TC/llvm-readelf" -h "$OUT/libarmhost.so" | sed -n '1,10p'
ls -l "$OUT/libarmhost.so"
echo "ANDROID_RUNTIME_OK"
