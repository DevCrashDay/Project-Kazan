#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
# Release-signed APK. Key: $KS / $KS_ALIAS / $KS_PASS, else <repo>/signing/tekken-release.jks
# (alias tekken) with the password in <repo>/signing/keystore-password.txt (never echoed).
# Usage: build-release.sh <export-dir> <out.apk> [abis] [versionCode]
set -euo pipefail
S=$KAZAN_ROOT/signing
export KS="${KS:-$S/tekken-release.jks}" KS_ALIAS="${KS_ALIAS:-tekken}"
KS_PASS="${KS_PASS:-$(tr -d '\r\n' < "$S/keystore-password.txt")}"; export KS_PASS
export VERSION_CODE="${4:-498100}"
bash "$(dirname "$0")/build-game.sh" "$1" "$2" "${3:-arm64-v8a}"
BT=/opt/android-sdk/build-tools/34.0.0
"$BT/apksigner" verify --print-certs "$2" | grep -E "Signer #1 certificate DN|SHA-256"
"$BT/aapt" dump badging "$2" | grep -E "^package|native-code|sdkVersion"
