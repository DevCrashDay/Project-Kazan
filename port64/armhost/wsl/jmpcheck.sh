#!/usr/bin/env bash
# Which setjmp-family symbols does a guest library import?
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
for f in "$@"; do
    echo "== $(basename "$f")"
    "$B/llvm-nm" -D --undefined-only "$f" | grep -Ei 'setjmp|longjmp' || echo "  (none)"
done
