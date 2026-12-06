#!/usr/bin/env bash
set +e
sudo -n true 2>/dev/null && echo "SUDO_NOPASSWD=yes" || echo "SUDO_NOPASSWD=no"
id
echo
echo "== ndk url heads =="
for u in \
  https://dl.google.com/android/repository/android-ndk-r27c-linux.zip \
  https://dl.google.com/android/repository/android-ndk-r28c-linux.zip \
  https://dl.google.com/android/repository/android-ndk-r26d-linux.zip
do
  code=$(curl -sS -o /dev/null -w '%{http_code} %{size_download}' --max-time 20 -r 0-0 "$u")
  len=$(curl -sSI --max-time 20 "$u" | tr -d '\r' | awk 'tolower($1)=="content-length:"{print $2}')
  echo "$code len=${len:-?} $u"
done
