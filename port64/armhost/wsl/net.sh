#!/usr/bin/env bash
set +e
echo "== dns =="
getent hosts dl.google.com || echo "dns fail"
echo
echo "== httpx =="
curl -sS -o /dev/null -w 'google-ndk   %{http_code} %{size_download}\n' -r 0-1023 --max-time 25 https://dl.google.com/android/repository/android-ndk-r27c-linux.zip
curl -sS -o /dev/null -w 'github       %{http_code} %{size_download}\n' -r 0-1023 --max-time 25 https://github.com
curl -sS -o /dev/null -w 'apt-archive  %{http_code} %{size_download}\n' -r 0-1023 --max-time 25 http://archive.ubuntu.com/ubuntu/
