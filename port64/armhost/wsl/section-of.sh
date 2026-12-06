#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Which section of libunity contains a vaddr, and how big are the PT_LOAD segments?
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
V=$(( 16#${1#0x} ))
echo "=== sections containing $1"
"$B/llvm-readelf" -S -W "$L" | awk -v v="$V" '
  /\[ *[0-9]+\]/ {
    name=$2; addr=strtonum("0x" $4); off=strtonum("0x" $5); size=strtonum("0x" $6);
    if (v >= addr && v < addr + size) printf "  %s addr=%#x off=%#x size=%#x\n", name, addr, off, size;
  }'
echo "=== program headers"
"$B/llvm-readelf" -l -W "$L" | sed -n '/Program Headers/,/Section to Segment/p' | head -20
