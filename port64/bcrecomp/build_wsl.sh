#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
set -euo pipefail

SRC_DIR="$KAZAN_ROOT/port64/bcrecomp"
BUILD_DIR="/tmp/bcrecomp_build"
OUT_WIN="$SRC_DIR/out"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR/src" "$BUILD_DIR/obj_host" "$BUILD_DIR/obj_arm64" "$BUILD_DIR/obj_x64_android"
mkdir -p "$OUT_WIN/arm64-v8a" "$OUT_WIN/x86_64" "$OUT_WIN/linux-x86_64"

cp "$SRC_DIR"/rt/*.h "$SRC_DIR"/rt/*.c "$BUILD_DIR/src/"
cp "$SRC_DIR"/gen/*.c "$BUILD_DIR/src/"

NPROC=$(nproc)
echo "[1/3] Compiling native 64-bit Linux (x86_64) objects with $NPROC parallel jobs..."
CFLAGS_HOST="-O1 -fPIC -Wall -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$BUILD_DIR/src"

pids=()
for cfile in "$BUILD_DIR"/src/*.c; do
    base=$(basename "$cfile" .c)
    gcc $CFLAGS_HOST -c "$cfile" -o "$BUILD_DIR/obj_host/$base.o" &
    pids+=($!)
    if (( ${#pids[@]} >= NPROC )); then
        wait "${pids[0]}"
        pids=("${pids[@]:1}")
    fi
done
for pid in "${pids[@]}"; do wait "$pid"; done

# Link shared library libBattleCore.so (Linux x86_64) excluding test_driver.o
LIB_OBJS=()
for o in "$BUILD_DIR"/obj_host/*.o; do
    if [[ "$(basename "$o")" != "test_driver.o" ]]; then
        LIB_OBJS+=("$o")
    fi
done

gcc -shared -o "$BUILD_DIR/libBattleCore.so" "${LIB_OBJS[@]}" -pthread -lz -lm
cp "$BUILD_DIR/libBattleCore.so" "$OUT_WIN/linux-x86_64/libBattleCore.so"

# Link standalone test driver against our native 64-bit libBattleCore.so!
gcc -O1 "$BUILD_DIR/obj_host/test_driver.o" "$BUILD_DIR/libBattleCore.so" \
    -Wl,-rpath,"$BUILD_DIR" -pthread -lz -lm -o "$BUILD_DIR/bcrecomp_test"

echo "[2/3] Compiling native Android arm64-v8a libBattleCore.so (NDK r27c, 16KB page-aligned)..."
NDK_BIN="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC_ARM64="$NDK_BIN/aarch64-linux-android21-clang"
CFLAGS_NDK="-O2 -fPIC -Wall -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$BUILD_DIR/src"

pids=()
for cfile in "$BUILD_DIR"/src/*.c; do
    base=$(basename "$cfile" .c)
    [[ "$base" == "test_driver" ]] && continue
    "$CC_ARM64" $CFLAGS_NDK -c "$cfile" -o "$BUILD_DIR/obj_arm64/$base.o" &
    pids+=($!)
    if (( ${#pids[@]} >= NPROC )); then
        wait "${pids[0]}"
        pids=("${pids[@]:1}")
    fi
done
for pid in "${pids[@]}"; do wait "$pid"; done

"$CC_ARM64" -shared -Wl,-z,max-page-size=16384 \
    -o "$OUT_WIN/arm64-v8a/libBattleCore.so" \
    "$BUILD_DIR"/obj_arm64/*.o -llog -lz -lm

echo "[3/3] Compiling native Android x86_64 libBattleCore.so (NDK r27c, 16KB page-aligned)..."
CC_X64="$NDK_BIN/x86_64-linux-android21-clang"
pids=()
for cfile in "$BUILD_DIR"/src/*.c; do
    base=$(basename "$cfile" .c)
    [[ "$base" == "test_driver" ]] && continue
    "$CC_X64" $CFLAGS_NDK -c "$cfile" -o "$BUILD_DIR/obj_x64_android/$base.o" &
    pids+=($!)
    if (( ${#pids[@]} >= NPROC )); then
        wait "${pids[0]}"
        pids=("${pids[@]:1}")
    fi
done
for pid in "${pids[@]}"; do wait "$pid"; done

"$CC_X64" -shared -Wl,-z,max-page-size=16384 \
    -o "$OUT_WIN/x86_64/libBattleCore.so" \
    "$BUILD_DIR"/obj_x64_android/*.o -llog -lz -lm

echo "=== Build Complete ==="
ls -lh "$BUILD_DIR/bcrecomp_test" "$OUT_WIN/linux-x86_64/libBattleCore.so" "$OUT_WIN/arm64-v8a/libBattleCore.so" "$OUT_WIN/x86_64/libBattleCore.so"
