#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Dump the undefined imports of a game library.
set -u
NM="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm"
LIB="${1:-$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libBattleCore.so}"
"$NM" -D --undefined-only "$LIB" | awk '{print $2}' | grep -v '^$' | sort > /tmp/imports.txt
echo "count: $(wc -l < /tmp/imports.txt)"
echo
tr '\n' ' ' < /tmp/imports.txt
echo
