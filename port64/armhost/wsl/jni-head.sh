#!/usr/bin/env bash
# Print the first 30 lines of the JNINativeInterface struct so the parser can be
# written against the real formatting.
set -eu
SR="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/jni.h"
awk '/struct JNINativeInterface \{/{p=1} p{print; n++} n>40{exit}' "$SR"
