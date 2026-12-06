#!/usr/bin/env bash
# Install a Linux Android SDK (build-tools + platform) inside WSL so the APK can
# be assembled without the Windows sandbox.
set -eux
export DEBIAN_FRONTEND=noninteractive
if ! command -v java >/dev/null 2>&1; then
  apt-get update
  apt-get install -y --no-install-recommends openjdk-17-jdk-headless
fi
SDK="$HOME/android-sdk"
mkdir -p "$SDK/cmdline-tools" "$HOME/dl"
cd "$HOME/dl"
if [ ! -f commandlinetools.zip ]; then
  curl -L -o commandlinetools.zip \
    https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip
fi
if [ ! -d "$SDK/cmdline-tools/latest" ]; then
  rm -rf "$SDK/cmdline-tools/tmp"
  unzip -q -o commandlinetools.zip -d "$SDK/cmdline-tools/tmp"
  mv "$SDK/cmdline-tools/tmp/cmdline-tools" "$SDK/cmdline-tools/latest"
  rm -rf "$SDK/cmdline-tools/tmp"
fi
yes | "$SDK/cmdline-tools/latest/bin/sdkmanager" --sdk_root="$SDK" --licenses >/dev/null || true
"$SDK/cmdline-tools/latest/bin/sdkmanager" --sdk_root="$SDK" \
  "build-tools;34.0.0" "platforms;android-34"
ls "$SDK/build-tools/34.0.0" | head
ls "$SDK/platforms/android-34/android.jar"
echo "SDK_OK"
