#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build the arm64 CRI shim (libcri_ware_unity.so) that runs the game's original
# 32-bit library inside the armhost emulator.
set -euo pipefail
R=$KAZAN_ROOT
SRC="$R/port64/armhost/host/src"
SHIM="$R/port64/scripts/cri_emu/shim"
NDK="$HOME/ndk/android-ndk-r27c"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$TC/aarch64-linux-android21-clang"
UNI="$R/port64/armhost/prebuilt/android-arm64"
OUT="$R/port64/scripts/natives/arm64-v8a"
mkdir -p "$OUT"

# the original 32-bit library travels inside the shim as a binary blob.
# objcopy derives the symbol name from the path it is given, so use a short
# relative name (cri_arm32.bin -> _binary_cri_arm32_bin_start/_end).
cp "$R/game/decoded/tekken/lib/armeabi-v7a/libcri_ware_unity.so" "$SHIM/cri_arm32.bin"
(cd "$SHIM" && "$TC/llvm-objcopy" -I binary -O elf64-littleaarch64 -B aarch64 \
  cri_arm32.bin cri_arm32.o)

# Every DllImport the game has must exist, or C# throws EntryPointNotFoundException and the calling
# flow aborts (the pack-opening screen after tutorial battle #1 hung on criAtomExPlayer_LimitLoopCount).
# Functions the shim does not forward to the emulated library fall back to the silent stub's answers.
grep -o 'visibility("default"))) [a-z0-9_ ]*\*\? *[A-Za-z0-9_]*(' "$SHIM/cri_shim.c" \
  | sed 's/.*[ *]\([A-Za-z0-9_]*\)($/\1/' | sort -u > "$SHIM/.shim_fns"
# generic forwarders for the remaining scalar-only criAtom* functions (gen_cri_forward.py docstring)
python3 "$R/port64/scripts/cri_emu/gen_cri_forward.py" "$R/port64/scripts/cri-pinvokes.tsv" \
  "$SHIM/.shim_fns" "$SHIM/cri_forward.c"
cat "$SHIM/cri_forward.c.names" >> "$SHIM/.shim_fns"
STUB="$R/port64/scripts/cri_stub/cri_stub.c"
{ grep -v '^CRI_EXPORT' "$STUB"
  grep '^CRI_EXPORT' "$STUB" | while IFS= read -r line; do
    fn="$(printf '%s' "$line" | sed 's/^CRI_EXPORT [^(]*[ *]\([A-Za-z0-9_]*\)(.*/\1/')"
    grep -qx "$fn" "$SHIM/.shim_fns" || printf '%s\n' "$line"
  done; } > "$SHIM/cri_fallback.c"
echo "fallback stubs: $(grep -c '^CRI_EXPORT' "$SHIM/cri_fallback.c") (shim forwards $(wc -l < "$SHIM/.shim_fns"))"

"$CC" -O2 -fPIC -shared \
  -I"$SRC" -I"$HOME/work/unicorn/include" -I"$R/port64/bcrecomp/rt" \
  -o "$OUT/libcri_ware_unity.so" \
  "$SHIM/cri_shim.c" "$SHIM/cri_forward.c" "$SHIM/cri_fallback.c" "$SHIM/crihle.c" \
  "$SRC/emu.c" "$SRC/elf32.c" "$SRC/thunks.c" "$SRC/hostlibc.c" "$SRC/jni.c" \
  "$SRC/egl.c" "$SRC/gles_gen.c" "$SRC/android_ndk.c" "$SRC/alog.c" \
  "$R/port64/armhost/apk/jni/jnibridge.c" \
  "$SHIM/cri_arm32.o" \
  "$UNI/libunicorn.so" \
  -llog -lm -lz -Wl,-soname,libcri_ware_unity.so

# libunicorn.so is a DT_NEEDED of the shim; ship it next to it
cp "$UNI/libunicorn.so" "$OUT/libunicorn.so"
"$TC/llvm-readelf" -d "$OUT/libcri_ware_unity.so" | grep NEEDED
"$TC/llvm-nm" -D --defined-only "$OUT/libcri_ware_unity.so" | grep -c " T "
ls -l "$OUT/libcri_ware_unity.so" "$OUT/libunicorn.so"