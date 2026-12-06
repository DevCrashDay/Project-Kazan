#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Precise diff: guest imports vs. the names the runtime can resolve.
# Any string literal in the host sources that looks like a symbol name counts as
# provided (the tables live in hostlibc.c, egl.c, android_ndk.c and jni.c).
set -eu
REPO=$KAZAN_ROOT
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
SRC="$REPO/port64/armhost/host/src"

: > /tmp/guest-imports.txt
for f in libBattleCore.so libmain.so libunity.so; do
    "$B/llvm-nm" -D --undefined-only "$REPO/game/decoded/tekken/lib/armeabi-v7a/$f" |
        awk '{print $2}' | sed 's/@.*//' >> /tmp/guest-imports.txt
done
sort -u /tmp/guest-imports.txt -o /tmp/guest-imports.txt

cat "$SRC"/*.c "$SRC"/*.h | grep -o '"[A-Za-z_][A-Za-z0-9_]*"' |
    tr -d '"' | sort -u > /tmp/provided.txt

echo "guest imports: $(wc -l < /tmp/guest-imports.txt), names in sources: $(wc -l < /tmp/provided.txt)"
comm -23 /tmp/guest-imports.txt /tmp/provided.txt | tee /tmp/missing.txt | sed 's/^/  /'
echo "missing: $(wc -l < /tmp/missing.txt)"
