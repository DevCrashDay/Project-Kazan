#!/usr/bin/env bash
# Cross-build Unicorn for Android x86_64 and x86 (the ABIs an emulator host uses
# natively). Running the runtime natively avoids translating our own JIT.
set -eux
NDK="$HOME/ndk/android-ndk-r27c"
WORK="$HOME/work/unicorn"
REPO_PATCH="$(cd "$(dirname "$0")" && pwd)/unicorn-tb-size.patch"
cd "$WORK"

# Round 138: cap the per-engine TCG buffer. The x86_64/aarch64 default is 1 GiB
# per uc_engine and this runtime creates one engine per guest thread (~44), so
# the guest kernel OOM-killed the app right after boot completed (VmRSS ~6 GiB
# with the guest heap at 253 MiB). Re-apply the patch if this checkout is fresh.
if ! grep -q "round 138" qemu/softmmu/vl.c; then
  patch -p1 < "$REPO_PATCH"
fi

build() {
  local abi="$1"
  rm -rf "build-android-$abi"
  cmake -G Ninja -S . -B "build-android-$abi" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="$abi" \
    -DANDROID_PLATFORM=android-21 \
    -DANDROID_STL=c++_static \
    -DCMAKE_BUILD_TYPE=Release \
    -DUNICORN_BUILD_TESTS=OFF \
    -DUNICORN_BUILD_SAMPLES=OFF \
    -DUNICORN_INSTALL=OFF
  ninja -C "build-android-$abi"
}

build x86_64
echo "X86_64_BUILD_OK"
ls -l build-android-x86_64/libunicorn.so
