#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build the C runtime natively (x86_64-linux, glibc) and run bctest against the
# real 32-bit game library. This is the development oracle for the arm64 build.
set -eu
REPO=$KAZAN_ROOT
SRC="$REPO/port64/armhost/host/src"
TEST="$REPO/port64/armhost/host/test"
UNI="$HOME/work/unicorn/build-linux-x86_64"
OUT="$HOME/work/build"
mkdir -p "$OUT"

CLANG_WARN="-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare"

gcc -O1 -g $CLANG_WARN \
  -I"$SRC" -I"$HOME/work/unicorn/include" \
  -o "$OUT/bctest" \
  "$SRC/emu.c" "$SRC/elf32.c" "$SRC/thunks.c" "$SRC/hostlibc.c" "$SRC/jni.c" "$SRC/egl.c" "$SRC/gles_gen.c" "$SRC/alog.c" "$TEST/bctest.c" \
  -L"$UNI" -lunicorn -lz -lm -Wl,-rpath,"$UNI"

echo "built $OUT/bctest"
