#!/usr/bin/env bash
# Disassemble a slice of an ARM32 library: dis.sh <lib.so> <start-hex> <end-hex>
set -eu
B="$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$B/llvm-objdump" -d --start-address="$2" --stop-address="$3" "$1"
