#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Debug copy of the arm64 libBattleCore with logcat lines for resource requests/results (tag bcr-req).
# Builds from a COPY of port64/bcrecomp (rt + gen) with the shipping flags (-O2 -ffp-contract=off).
# Output: game/custom/bcr_debug/libBattleCore.so. The shared port64/bcrecomp sources are not modified.
set -u
SRC=$KAZAN_ROOT/port64/bcrecomp
OUT=$KAZAN_ROOT/game/custom/bcr_debug
mkdir -p $OUT
B=/tmp/se_bcr_debug
mkdir -p $B/src $B/obj
for f in $SRC/rt/*.h $SRC/rt/*.c $SRC/rt/*.inc $SRC/gen/*.c; do
  t=$B/src/$(basename $f)
  [ "$(basename $f)" = exports_shim.c ] && continue
  cmp -s $f $t || { cp $f $t; rm -f $B/obj/$(basename $f .c).o; }
done
cp $SRC/gen/exports_shim.c $B/src/exports_shim.c
for f in lifted_11 lifted_12; do cp $SRC/gen/$f.c $B/src/$f.c; rm -f $B/obj/$f.o; done
python3 "$(dirname "$0")/patch_debug.py" $B/src
rm -f $B/obj/exports_shim.o
cd $B
W="-ffp-contract=off -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$B/src"
CC=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android21-clang
ls src/*.c | grep -v test_driver | xargs -P 4 -I{} sh -c 'o=obj/$(basename {} .c).o; [ -s "$o" ] || '"$CC"' -O2 -fPIC '"$W"' -c {} -o "$o" || echo "FAIL {}"'
$CC -shared -Wl,-z,max-page-size=16384 -o $B/libBattleCore.so obj/*.o -llog -lz -lm && echo LINKED
$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip --strip-debug -o $OUT/libBattleCore.so $B/libBattleCore.so && echo DONE
