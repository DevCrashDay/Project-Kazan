#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Verify and strip the built Unicorn libraries, then publish them into the repo.
set -eux
NDK="$HOME/ndk/android-ndk-r27c"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
REPO=$KAZAN_ROOT/port64/armhost/prebuilt
mkdir -p "$REPO/android-arm64" "$REPO/linux-x86_64"

echo "== android arm64 =="
file "$HOME/work/unicorn/build-android-arm64/libunicorn.so"
"$TC/llvm-readelf" -h "$HOME/work/unicorn/build-android-arm64/libunicorn.so" | sed -n '1,20p'
cp "$HOME/work/unicorn/build-android-arm64/libunicorn.so" "$REPO/android-arm64/libunicorn.so"
"$TC/llvm-strip" --strip-unneeded "$REPO/android-arm64/libunicorn.so"
ls -l "$REPO/android-arm64/"

echo "== linux x86_64 (dev oracle) =="
file "$HOME/work/unicorn/build-linux-x86_64/libunicorn.so.2"
cp -L "$HOME/work/unicorn/build-linux-x86_64/libunicorn.so.2" "$REPO/linux-x86_64/libunicorn.so"
cp -r "$HOME/work/unicorn/include" "$REPO/../include" 2>/dev/null || true
ls -l "$REPO/linux-x86_64/"

echo "PUBLISH_OK"
