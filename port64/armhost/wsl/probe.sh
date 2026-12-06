#!/usr/bin/env bash
set +e
echo "== tools =="
for t in clang gcc cc cmake ninja make git python3 unzip zip file curl wget pkg-config ld.lld lld llvm-ar ar; do
  p=$(command -v "$t")
  printf '%-12s %s\n' "$t" "${p:-MISSING}"
done

echo
echo "== versions =="
clang --version 2>/dev/null | head -2
gcc --version 2>/dev/null | head -1
cmake --version 2>/dev/null | head -1
ninja --version 2>/dev/null
python3 --version 2>/dev/null

echo
echo "== existing ndk / sdk =="
ls -d /opt/android* /opt/*ndk* /usr/local/android* "$HOME"/android* "$HOME"/Android* "$HOME"/ndk* 2>/dev/null
echo "ANDROID_NDK_HOME=${ANDROID_NDK_HOME:-unset}"
echo "ANDROID_HOME=${ANDROID_HOME:-unset}"

echo
echo "== disk =="
df -h / /mnt/c 2>/dev/null

echo
echo "== cpu / mem =="
nproc
free -g | head -2
