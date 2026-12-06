#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Assemble port64/armhost/guesttest/jmpthunk.S for armv7 and print the instruction
# words, so they can be pasted into thunks.c as the setjmp/longjmp thunk code.
set -eu
REPO=$KAZAN_ROOT
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
OUT=/tmp/jmpthunk
"$B/armv7a-linux-androideabi21-clang" -c -o "$OUT.o" "$REPO/port64/armhost/guesttest/jmpthunk.S"
"$B/llvm-objcopy" -O binary --only-section=.text "$OUT.o" "$OUT.bin"
"$B/llvm-objdump" -d "$OUT.o"
echo "--- words"
xxd -e -g4 "$OUT.bin" | awk '{printf "0x%s, ", $2} END {print ""}'
xxd -e -g4 "$OUT.bin" | awk '{print "    " $2 ","}'
