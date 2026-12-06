#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build Unicorn 2.0.1 natively for x86_64-linux (development/test loop).
set -eux
SRC=$KAZAN_ROOT/port64/armhost/third_party/unicorn-2.0.1
WORK="$HOME/work"
mkdir -p "$WORK"
if [ ! -d "$WORK/unicorn/src" ]; then
  rsync -a --exclude 'build-*' --exclude '.git' "$SRC/" "$WORK/unicorn/"
fi
cd "$WORK/unicorn"
rm -rf build-linux-x86_64
cmake -G Ninja -S . -B build-linux-x86_64 \
  -DCMAKE_BUILD_TYPE=Release \
  -DUNICORN_ARCHS=arm \
  -DUNICORN_BUILD_TESTS=OFF \
  -DUNICORN_BUILD_SAMPLES=OFF \
  -DUNICORN_INSTALL=OFF
ninja -C build-linux-x86_64
echo "== artifacts =="
find build-linux-x86_64 -name 'libunicorn*' -o -name '*.a' | head -20
file build-linux-x86_64/libunicorn.so 2>/dev/null || true
echo "NATIVE_BUILD_OK"
