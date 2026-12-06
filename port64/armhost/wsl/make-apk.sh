#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build the APK, install it on the connected emulator and dump the log.
set -u
REPO=$KAZAN_ROOT
DEV="${1:-127.0.0.1:6610}"
bash "$REPO/port64/armhost/wsl/build-runtime-android.sh" >/dev/null || exit 1
bash "$REPO/port64/armhost/wsl/build-apk.sh" >/dev/null || exit 1
cp "$HOME/work/apk/armhost.apk" "$REPO/port64/armhost/apk/out/armhost.apk"
echo "APK built"
