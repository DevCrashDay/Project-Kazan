#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
set -euo pipefail

SRC_DIR="$KAZAN_ROOT/port64/bcrecomp"
BUILD_DIR="/tmp/bcrecomp_build"
OUT_WIN="$SRC_DIR/out"

NDK_BIN="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC_ARM64="$NDK_BIN/aarch64-linux-android21-clang"
CC_X64="$NDK_BIN/x86_64-linux-android21-clang"

CFLAGS_HOST="-O1 -fPIC -Wall -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$BUILD_DIR/src"
CFLAGS_NDK="-O2 -fPIC -Wall -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$BUILD_DIR/src"

cp "$SRC_DIR"/rt/*.h "$BUILD_DIR/src/"

changed=()
for src_f in "$SRC_DIR"/rt/*.c "$SRC_DIR"/gen/*.c; do
    base=$(basename "$src_f")
    dst_f="$BUILD_DIR/src/$base"
    if [[ ! -f "$dst_f" ]] || ! cmp -s "$src_f" "$dst_f"; then
        cp "$src_f" "$dst_f"
        changed+=("$(basename "$base" .c)")
    fi
done

echo "Changed translation units (${#changed[@]}): ${changed[*]:-none}"

pids=()
for base in "${changed[@]}"; do
    cfile="$BUILD_DIR/src/$base.c"
    gcc $CFLAGS_HOST -c "$cfile" -o "$BUILD_DIR/obj_host/$base.o" &
    pids+=($!)
    if [[ "$base" != "test_driver" ]]; then
        "$CC_ARM64" $CFLAGS_NDK -c "$cfile" -o "$BUILD_DIR/obj_arm64/$base.o" &
        pids+=($!)
        "$CC_X64" $CFLAGS_NDK -c "$cfile" -o "$BUILD_DIR/obj_x64_android/$base.o" &
        pids+=($!)
    fi
done
for pid in "${pids[@]}"; do wait "$pid"; done

LIB_OBJS=()
for o in "$BUILD_DIR"/obj_host/*.o; do
    if [[ "$(basename "$o")" != "test_driver.o" ]]; then
        LIB_OBJS+=("$o")
    fi
done

gcc -shared -o "$BUILD_DIR/libBattleCore.so" "${LIB_OBJS[@]}" -pthread -lz -lm
cp "$BUILD_DIR/libBattleCore.so" "$OUT_WIN/linux-x86_64/libBattleCore.so"

gcc -O1 "$BUILD_DIR/obj_host/test_driver.o" "$BUILD_DIR/libBattleCore.so" \
    -Wl,-rpath,"$BUILD_DIR" -pthread -lz -lm -o "$BUILD_DIR/bcrecomp_test"

"$CC_ARM64" -shared -Wl,-z,max-page-size=16384 \
    -o "$OUT_WIN/arm64-v8a/libBattleCore.so" \
    "$BUILD_DIR"/obj_arm64/*.o -llog -lz -lm

"$CC_X64" -shared -Wl,-z,max-page-size=16384 \
    -o "$OUT_WIN/x86_64/libBattleCore.so" \
    "$BUILD_DIR"/obj_x64_android/*.o -llog -lz -lm

echo "=== Running /tmp/bcrecomp_build/bcrecomp_test ==="
"$BUILD_DIR/bcrecomp_test"
