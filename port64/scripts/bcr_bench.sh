#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
# Build bcrecomp's test driver for Android arm64 and link it against a given libBattleCore.so.
# Usage (WSL): bash port64/scripts/bcr_bench.sh <libBattleCore.so> <out-dir>
# Then: adb push <out-dir>/{bcrecomp_test,libBattleCore.so} /data/local/tmp/bcb/ and run
#       LD_LIBRARY_PATH=/data/local/tmp/bcb /data/local/tmp/bcb/bcrecomp_test 600
set -eu
LIB=$1; OUT=$2; mkdir -p "$OUT"
SRC=$KAZAN_ROOT/port64/bcrecomp/rt
CC=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android21-clang
cp "$LIB" "$OUT/libBattleCore.so"
$CC -O2 -fPIE -pie -I$SRC $SRC/test_driver.c -L"$OUT" -lBattleCore -llog -lz -lm -o "$OUT/bcrecomp_test"
echo built "$OUT/bcrecomp_test"
