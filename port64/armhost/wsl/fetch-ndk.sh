#!/usr/bin/env bash
# user: fetch the Linux Android NDK (no root needed)
set -u
mkdir -p "$HOME/dl"
cd "$HOME/dl"
URL=https://dl.google.com/android/repository/android-ndk-r27c-linux.zip
OUT=android-ndk-r27c-linux.zip
echo "start $(date -Is)"
wget -c -q --show-progress --progress=dot:giga -O "$OUT" "$URL" 2>&1 || \
  wget -c -O "$OUT" "$URL"
echo "done $(date -Is)"
ls -l "$OUT"
sha1sum "$OUT"
