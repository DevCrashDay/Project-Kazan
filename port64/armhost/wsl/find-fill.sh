#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Does the guest library contain the 0x0C0C0C0C fill value anywhere?
set -eu
L=$KAZAN_ROOT/game/decoded/tekken/lib/armeabi-v7a/libunity.so
echo "offset: $(printf '\\x0c\\x0c\\x0c\\x0c' | xargs -0 printf '%s')"
python3 - "$L" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
needle = b'\x0c\x0c\x0c\x0c'
hits = []
i = data.find(needle)
while i >= 0 and len(hits) < 20:
    hits.append(i)
    i = data.find(needle, i + 1)
print("hits:", len(hits))
for h in hits:
    print(hex(h), data[max(0, h - 8):h + 12])
PY
