#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
set -euo pipefail

OUT="$KAZAN_ROOT/port64/bcrecomp/out"

for target in arm64-v8a x86_64 linux-x86_64; do
    so="$OUT/$target/libBattleCore.so"
    echo "============================================================"
    echo "TARGET: $target ($so)"
    echo "============================================================"
    ls -lh "$so"
    file "$so"
    readelf -h "$so" | grep -E "Class:|Data:|Machine:|Type:"
    echo "--- LOAD segments (16KB page alignment check) ---"
    readelf -l "$so" | grep -A 1 "LOAD"
    echo "--- Dynamic NEEDED & TEXTREL check ---"
    readelf -d "$so" | grep -E "NEEDED|TEXTREL|SONAME" || true
    echo "--- Exported BattleCore / JNI symbol counts ---"
    total_exp=$(nm -D --defined-only "$so" | wc -l)
    bc_exp=$(nm -D --defined-only "$so" | grep -cE " (BattleCore|StartBattleCore|StopBattleCore|Set_BattleCore|JNI_OnLoad)" || true)
    echo "Total dynamic defined symbols: $total_exp | BattleCore+JNI exports: $bc_exp"
done
