#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Read words from libunity at a vaddr: vword.sh <vaddr-hex> [count]
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
V=$(( 16#${1#0x} ))
N="${2:-1}"
# .text is the only section with code; its vaddr is the first exec section.
"$B/llvm-objcopy" --dump-section=.text=/tmp/utext.bin "$L" >/dev/null
read -r TV TS < <("$B/llvm-readelf" -S "$L" | awk '/ .text /{print $4, $5; exit}')
OFF=$(( V - 0x$TV ))
echo "vaddr $1 -> .text vaddr 0x$TV, file offset 0x$(printf %x $OFF)"
dd if=/tmp/utext.bin bs=1 skip=$OFF count=$(( 4 * N )) 2>/dev/null | od -An -tx4 -v
