#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# List zlib-related undefined symbols in the guest libraries.
B=~/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin
D=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a
for f in "$D"/*.so; do
  echo "== $(basename "$f")"
  "$B/llvm-readelf" -sW "$f" 2>/dev/null | awk '$7=="UND" {print $8}' \
    | grep -Ei 'inflate|deflate|compress|uncompress|crc32|adler32' | sort -u
done
