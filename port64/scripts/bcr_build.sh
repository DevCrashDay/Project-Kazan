#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
# port64: rebuild bcrecomp host test lib + Android arm64 libBattleCore.so, limited parallelism.
set -u
SRC=$KAZAN_ROOT/port64/bcrecomp
B=${BCR_DIR:-/tmp/bcrecomp_build}
# -O2: -O3 measured no faster on LDPlayer (handoff/BUILD-test53-perf.md). -ffp-contract=off is required: ARMv7 VFP/NEON never fuses multiply+add (VRSQRTS, VMUL then VADD), and
# clang/gcc would otherwise emit fmadd/fmsub -> results differ from 32-bit players (check_no_fma.sh).
OPT="${BCR_OPT:--O2} -ffp-contract=off ${BCR_DEFS:-}"
mkdir -p $B/src $B/obj_host $B/obj_arm64
# flags changed since the last build -> drop all objects
[ "$(cat $B/flags.txt 2>/dev/null)" = "$OPT" ] || { rm -f $B/obj_host/*.o $B/obj_arm64/*.o; echo "$OPT" > $B/flags.txt; echo "clean build: $OPT"; }
for f in $SRC/rt/*.h $SRC/rt/*.c $SRC/rt/*.inc $SRC/gen/*.c; do
  t=$B/src/$(basename $f); cmp -s $f $t || { cp $f $t; rm -f $B/obj_host/$(basename $f .c).o $B/obj_arm64/$(basename $f .c).o; }
done
# exports_shim includes the .inc: rebuild it whenever the .inc changed
for inc in $B/src/*.inc; do [ "$inc" -nt $B/obj_host/exports_shim.o ] && rm -f $B/obj_host/exports_shim.o $B/obj_arm64/exports_shim.o; done
cd $B
W="-Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$B/src"
ls src/*.c | xargs -P 4 -I{} sh -c 'o=obj_host/$(basename {} .c).o; [ -s "$o" ] || gcc '"$OPT"' -fPIC '"$W"' -c {} -o "$o" || echo "FAIL host {}"'
gcc -shared -o libBattleCore.so $(ls obj_host/*.o | grep -v test_driver) -pthread -lz -lm && \
gcc -O1 obj_host/test_driver.o libBattleCore.so -Wl,-rpath,$B -pthread -lz -lm -o bcrecomp_test && echo HOST-LINKED
CC=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android21-clang
ls src/*.c | grep -v test_driver | xargs -P 4 -I{} sh -c 'o=obj_arm64/$(basename {} .c).o; [ -s "$o" ] || '"$CC"' '"$OPT"' -gline-tables-only -fPIC '"$W"' -c {} -o "$o" || echo "FAIL arm64 {}"'
$CC -shared -Wl,-z,max-page-size=16384 -o ${BCR_OUT:-$SRC/out/arm64-v8a/libBattleCore.so} obj_arm64/*.o -llog -lz -lm && echo ARM64-LINKED
# ship a stripped copy; keep the unstripped one (line tables -> lifted_NN.c:line -> guest label) for crash triage
[ -n "${BCR_OUT:-}" ] && exit 0  # side builds (BCR_OUT set) do not touch natives/
$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip --strip-debug -o $KAZAN_ROOT/port64/scripts/natives/arm64-v8a/libBattleCore.so $SRC/out/arm64-v8a/libBattleCore.so && echo ARM64-STRIPPED-TO-NATIVES
