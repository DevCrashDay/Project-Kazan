#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
# Swap the managed code (libil2cpp.so of every ABI + global-metadata.dat) of a fresh IL2CPP export into an
# existing signed APK and re-sign with the release key. For C#-only changes: keeps every native lib,
# asset and versionCode of the input APK.
#   replace-managed.sh <in.apk> <export "New Unity Project" dir> <out.apk>
# Optional EXTRA="apk/path=/local/file ..." also replaces those entries (stored uncompressed), e.g.
#   EXTRA="assets/bin/Data/globalgamemanagers=/mnt/c/.../data41/globalgamemanagers"
set -euo pipefail
APK="$1"; EXP="$2"; OUT="$3"
S=$KAZAN_ROOT/signing
KS="$S/tekken-release.jks"
KS_PASS="$(tr -d '\r\n' < "$S/keystore-password.txt")"
BT=/opt/android-sdk/build-tools/34.0.0
W="$HOME/work/port64/replace-managed"
rm -rf "$W"; mkdir -p "$W/stage" "$W/tmp"
cp "$APK" "$W/tmp/apk.apk"
ENTRIES=()
for ABI in arm64-v8a armeabi-v7a; do
  if unzip -l "$APK" "lib/$ABI/libil2cpp.so" >/dev/null 2>&1; then
    mkdir -p "$W/stage/lib/$ABI"
    cp "$EXP/src/main/jniLibs/$ABI/libil2cpp.so" "$W/stage/lib/$ABI/" ; ENTRIES+=("lib/$ABI/libil2cpp.so")
  fi
done
M=assets/bin/Data/Managed/Metadata/global-metadata.dat
mkdir -p "$W/stage/$(dirname $M)"; cp "$EXP/src/main/$M" "$W/stage/$M"; ENTRIES+=("$M")
for PAIR in ${EXTRA:-}; do
  E="${PAIR%%=*}"; F="${PAIR#*=}"
  mkdir -p "$W/stage/$(dirname "$E")"; cp "$F" "$W/stage/$E"; ENTRIES+=("$E")
done
(cd "$W/tmp" && zip -q -d apk.apk "${ENTRIES[@]}" 'META-INF/*' 2>/dev/null) || true
(cd "$W/stage" && zip -q -0 "$W/tmp/apk.apk" "${ENTRIES[@]}")
"$BT/zipalign" -f -p 4 "$W/tmp/apk.apk" "$W/tmp/aligned.apk"
"$BT/apksigner" sign --ks "$KS" --ks-pass "pass:$KS_PASS" --key-pass "pass:$KS_PASS" \
  --ks-key-alias tekken --out "$OUT" "$W/tmp/aligned.apk"
echo "replaced: ${ENTRIES[*]}"; ls -l "$OUT"
