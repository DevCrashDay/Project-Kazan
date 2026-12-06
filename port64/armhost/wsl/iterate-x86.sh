#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build the x86_64 runtime and APK, then stage the APK for the Windows side,
# which does the install/launch (adb lives on Windows).
set -eu
REPO=$KAZAN_ROOT
export ARMHOST_ABI=x86_64 ARMHOST_DATA=1

bash "$REPO/port64/armhost/wsl/build-runtime-x86.sh" >/tmp/build-rt.log 2>&1 \
  || { echo "runtime build failed"; tail -25 /tmp/build-rt.log; exit 1; }
bash "$REPO/port64/armhost/wsl/build-apk.sh" >/tmp/build-apk.log 2>&1 \
  || { echo "apk build failed"; tail -25 /tmp/build-apk.log; exit 1; }
cp "$HOME/work/apk/armhost.apk" "$REPO/port64/armhost/apk/out/armhost.apk"
ls -l "$REPO/port64/armhost/apk/out/armhost.apk"
echo "STAGED"
