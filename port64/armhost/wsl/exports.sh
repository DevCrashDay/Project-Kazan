#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Dump exports matching a pattern.
set -u
NM="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm"
LIB="${1:-$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libBattleCore.so}"
PAT="${2:-.}"
"$NM" -D --defined-only "$LIB" | awk '{print $3}' | grep -E "$PAT" | sort
