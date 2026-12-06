#!/usr/bin/env bash
# Fails if a 64-bit libBattleCore contains fused multiply-add instructions.
# ARMv7 VFP/NEON (VMUL+VADD, VRSQRTS, ...) rounds the product separately; a fused op changes the
# result bits and can desync 64-bit vs 32-bit players. Build with -ffp-contract=off.
# Usage (WSL): bash port64/bcrecomp/check_no_fma.sh <libBattleCore.so> [arm64|x86_64]
set -u
LIB=$1; ARCH=${2:-arm64}
OBJDUMP=$HOME/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump
if [[ $ARCH == arm64 ]]; then PAT='\s(fmadd|fmsub|fnmadd|fnmsub|fmla|fmls)\s'; else PAT='\svf(n?)m(add|sub)'; fi
N=$("$OBJDUMP" -d --no-show-raw-insn "$LIB" | grep -cE "$PAT")
echo "fused multiply-add instructions in $(basename "$LIB") ($ARCH): $N"
[[ $N == 0 ]]
