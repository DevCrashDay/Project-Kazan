#!/usr/bin/env bash
# How does bionic declare the libc data symbols the guest imports?
set -eu
SR="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include"
grep -rn 'extern.*_ctype_' "$SR/ctype.h"
grep -rn 'extern.*_tolower_tab_\|extern.*_toupper_tab_' "$SR"/*.h || true
grep -rn 'extern.*__sF\b' "$SR/stdio.h" || true
grep -rn '__stack_chk_guard' "$SR"/*.h || true
