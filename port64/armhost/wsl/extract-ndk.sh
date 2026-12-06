#!/usr/bin/env bash
# Extract the Linux NDK into ~/ndk (no root needed)
set -eux
mkdir -p "$HOME/ndk"
cd "$HOME/dl"
if [ -d "$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin" ]; then
  echo "NDK already extracted"
  exit 0
fi
unzip -q -o android-ndk-r27c-linux.zip -d "$HOME/ndk"
ls "$HOME/ndk"
"$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" --version
echo "NDK_OK"
