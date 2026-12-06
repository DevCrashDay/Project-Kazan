#!/usr/bin/env bash
# Print the layout of the guest's struct stat (armv7 bionic) using clang.
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
SR="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/sysroot"
printf '#include <sys/stat.h>\nstruct stat g_stat;\n' > /tmp/statlayout.c
"$B/clang" -target armv7a-linux-androideabi21 --sysroot="$SR" -fsyntax-only \
  -Xclang -fdump-record-layouts-complete /tmp/statlayout.c 2>&1 | awk '/struct stat$/{p=1} p' | head -40
