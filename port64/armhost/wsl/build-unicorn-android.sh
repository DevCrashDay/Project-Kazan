#!/usr/bin/env bash
# Cross-build Unicorn 2.0.1 for Android arm64-v8a with NDK r27c.
set -eux
NDK="$HOME/ndk/android-ndk-r27c"
WORK="$HOME/work/unicorn"
REPO_PATCH="$(cd "$(dirname "$0")" && pwd)/unicorn-tb-size.patch"
cd "$WORK"
# Round 138: the same per-engine TCG-buffer cap as the x86_64 build (see
# unicorn-tb-size.patch): 1 GiB per engine x ~44 engines OOM-killed the app.
if ! grep -q "round 138" qemu/softmmu/vl.c; then
  patch -p1 < "$REPO_PATCH"
fi
rm -rf build-android-arm64
cmake -G Ninja -S . -B build-android-arm64 \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-21 \
  -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release \
  -DUNICORN_ARCHS=arm \
  -DUNICORN_BUILD_TESTS=OFF \
  -DUNICORN_BUILD_SAMPLES=OFF \
  -DUNICORN_INSTALL=OFF
ninja -C build-android-arm64
echo "== artifacts =="
ls -l build-android-arm64/libunicorn.so* 2>/dev/null || true
file build-android-arm64/libunicorn.so.2 2>/dev/null || true
echo "ANDROID_BUILD_OK"
