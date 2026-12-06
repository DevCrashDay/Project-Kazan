#!/usr/bin/env bash
# Printf-family imports of a guest library (to spot fortified variants we do not
# implement, e.g. __snprintf_chk).
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
for f in "$@"; do
    echo "== $(basename "$f")"
    "$B/llvm-nm" -D --undefined-only "$f" | awk '{print $2}' |
        sed 's/@.*//' | grep -Ei 'printf|chk|strl'

done
