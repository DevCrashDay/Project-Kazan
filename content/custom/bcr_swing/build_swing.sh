#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Swing-bone probe build of the arm64 libBattleCore (logcat tag bcr-swing).
# Builds from a COPY of port64/bcrecomp (rt + gen), shipping flags. Output: game/custom/bcr_swing/libBattleCore.so
set -u
SRC=$KAZAN_ROOT/port64/bcrecomp
OUT=$KAZAN_ROOT/game/custom/bcr_swing
B=/tmp/swing_bcr
mkdir -p $B/src $B/obj
PATCHED="lifted_00 lifted_04 lifted_05 lifted_06 lifted_11 lifted_14 exports_shim"
for f in $SRC/rt/*.h $SRC/rt/*.c $SRC/rt/*.inc $SRC/gen/*.c; do
  n=$(basename $f); t=$B/src/$n
  case " $PATCHED " in *" ${n%.c} "*) continue;; esac
  cmp -s $f $t || { cp $f $t; rm -f $B/obj/${n%.c}.o; }
done
for f in $PATCHED; do cp $SRC/gen/$f.c $B/src/$f.c; rm -f $B/obj/$f.o; done
python3 $OUT/patch_swing.py $B/src || exit 1
cd $B
W="-ffp-contract=off -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$B/src"
CC=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android21-clang
ls src/*.c | grep -v test_driver | xargs -P 4 -I{} sh -c 'o=obj/$(basename {} .c).o; [ -s "$o" ] || '"$CC"' -O2 -fPIC '"$W"' -c {} -o "$o" || { echo "FAIL {}"; touch FAILED; }'
[ -e FAILED ] && { rm -f FAILED; echo BUILD-FAILED; exit 1; }
$CC -shared -Wl,-z,max-page-size=16384 -o $B/libBattleCore.so obj/*.o -llog -lz -lm && echo LINKED
$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip --strip-debug -o $OUT/libBattleCore.so $B/libBattleCore.so && echo DONE
