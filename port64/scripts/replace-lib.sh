#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
# Replace one .so inside a signed APK and re-sign it with the D-07 release key.
# Much faster than a full build-game.sh run when only a native library changes.
#   replace-lib.sh <in.apk> <new.so> <out.apk> [abi]
set -euo pipefail
APK="$1"; SO="$2"; OUT="$3"; ABI="${4:-arm64-v8a}"
S=$KAZAN_ROOT/signing
KS="$S/tekken-release.jks"
KS_PASS="$(tr -d '\r\n' < "$S/keystore-password.txt")"
BT=/opt/android-sdk/build-tools/34.0.0
W="$HOME/work/port64/replace"
rm -rf "$W"; mkdir -p "$W/stage/lib/$ABI" "$W/tmp"
NAME="$(basename "$SO")"
cp "$SO" "$W/stage/lib/$ABI/$NAME"
cp "$APK" "$W/tmp/apk.apk"
# Drop the old entry and the old signature, add the new .so uncompressed.
(cd "$W/tmp" && zip -q -d apk.apk "lib/$ABI/$NAME" 'META-INF/*' 2>/dev/null) || true
(cd "$W/stage" && zip -q -0 "$W/tmp/apk.apk" "lib/$ABI/$NAME")
"$BT/zipalign" -f -p 4 "$W/tmp/apk.apk" "$W/tmp/aligned.apk"
"$BT/apksigner" sign --ks "$KS" --ks-pass "pass:$KS_PASS" --key-pass "pass:$KS_PASS" \
  --ks-key-alias tekken --out "$OUT" "$W/tmp/aligned.apk"
ls -l "$OUT"
