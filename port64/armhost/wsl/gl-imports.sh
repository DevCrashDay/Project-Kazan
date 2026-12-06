#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# List the GL/EGL symbols the game's 32-bit libraries import.
set -u
NM="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm"
DIR=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a
for f in libunity.so libBattleCore.so libcri_ware_unity.so libmain.so; do
  echo "== $f =="
  "$NM" -D --undefined-only "$DIR/$f" 2>/dev/null | awk '{print $2}' \
    | grep -E '^(gl|egl)' | sort -u | tr '\n' ' '
  echo
done
