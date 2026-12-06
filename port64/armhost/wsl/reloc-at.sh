#!/usr/bin/env bash
# Which import sits at a given GOT vaddr?  reloc-at.sh <lib.so> <vaddr-hex>
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$B/llvm-readelf" -r "$1" | grep -i "$2"
