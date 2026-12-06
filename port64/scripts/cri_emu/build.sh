#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build critest against the native (glibc) armhost runtime + Unicorn.
# -D_GNU_SOURCE: glibc ucontext REG_* and gettid.
# jni.h: the NDK's VM-neutral copy in a local dir (the NDK sysroot must not be on
# the include path: it would shadow glibc's sched.h/signal.h).
set -eu
REPO=$KAZAN_ROOT
SRC="$REPO/port64/armhost/host/src"
TEST="$REPO/port64/scripts/cri_emu"
UNI="$HOME/work/unicorn/build-linux-x86_64"
OUT="$HOME/work/build"
JNI_H="${JNI_H:-$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/jni.h}"
mkdir -p "$OUT" "$TEST/include"
if [ ! -f "$TEST/include/jni.h" ]; then cp "$JNI_H" "$TEST/include/jni.h"; fi
gcc -O1 -g -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
  -I"$TEST/include" -I"$SRC" -I"$HOME/work/unicorn/include" -I"$REPO/port64/bcrecomp/rt" \
  -o "$OUT/critest" \
  "$SRC/emu.c" "$SRC/elf32.c" "$SRC/thunks.c" "$SRC/hostlibc.c" "$SRC/jni.c" "$SRC/egl.c" "$SRC/gles_gen.c" "$SRC/alog.c" "$SRC/android_ndk.c" "$REPO/port64/armhost/apk/jni/jnibridge.c" "$TEST/critest.c" "$TEST/shim/crihle.c" \
  -L"$UNI" -lunicorn -lz -lm -Wl,-rpath,"$UNI"
echo "built $OUT/critest"
