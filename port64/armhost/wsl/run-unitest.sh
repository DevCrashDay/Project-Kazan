#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build and run unitest: libmain + libunity + Unity's JNI_OnLoad.
set -eu
REPO=$KAZAN_ROOT
SRC="$REPO/port64/armhost/host/src"
TEST="$REPO/port64/armhost/host/test"
UNI="$HOME/work/unicorn/build-linux-x86_64"
OUT="$HOME/work/build"
mkdir -p "$OUT"

gcc -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
  -I"$SRC" -I"$HOME/work/unicorn/include" \
  -o "$OUT/unitest" \
  "$SRC/emu.c" "$SRC/elf32.c" "$SRC/thunks.c" "$SRC/hostlibc.c" "$SRC/jni.c" \
  "$TEST/unitest.c" \
  -L"$UNI" -lunicorn -lz -lm -Wl,-rpath,"$UNI"

cd "$REPO"
timeout 240 "$OUT/unitest" "$@" 2>&1
