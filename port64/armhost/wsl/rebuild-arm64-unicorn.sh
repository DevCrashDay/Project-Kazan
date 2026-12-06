#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Rebuild the arm64 Unicorn with the current TCG-buffer patch, then the arm64
# runtime and APK. The arm64 libunicorn prebuilt predates round 149's 32 MiB ->
# 256 MiB change, so a phone build linked against it still has the too-small
# buffer that round 149 proved crashes Unicorn in a long run.
set -eu
W="$HOME/work/unicorn"
cd "$W"
grep -n "tcg_exec_init" qemu/softmmu/vl.c || true
sed -i 's/tcg_exec_init(uc, 32 \* 1024 \* 1024)/tcg_exec_init(uc, 256 * 1024 * 1024)/' qemu/softmmu/vl.c
echo "after:"
grep -n "tcg_exec_init" qemu/softmmu/vl.c
ninja -C build-android-arm64
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$B/llvm-strip" --strip-unneeded build-android-arm64/libunicorn.so
REPO=$KAZAN_ROOT
cp build-android-arm64/libunicorn.so "$REPO/port64/armhost/prebuilt/android-arm64/libunicorn.so"
cd "$REPO"
ARMHOST_ABI=arm64 ARMHOST_DATA=1 bash port64/armhost/wsl/build-runtime-android.sh
ARMHOST_ABI=arm64 ARMHOST_DATA=1 bash port64/armhost/wsl/build-apk-arm64.sh
ls -l "$REPO/port64/armhost/apk/out/armhost-arm64.apk"
sha256sum "$REPO/port64/armhost/apk/out/armhost-arm64.apk"
echo ARM64_REBUILD_OK
