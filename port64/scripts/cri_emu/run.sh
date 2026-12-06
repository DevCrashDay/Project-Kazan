#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Build (if needed) and run the CRI test: load, Atom init, ACF+ACB, play a cue.
set -u
REPO=$KAZAN_ROOT
OUT="$REPO/port64/scripts/cri_emu/out"
mkdir -p "$OUT"
bash "$REPO/port64/scripts/cri_emu/build.sh" >"$OUT/build.log" 2>&1 || { echo BUILD_FAIL; tail -20 "$OUT/build.log"; exit 1; }
cd "$REPO"
timeout 120 "$HOME/work/build/critest" game/decoded/tekken/lib/armeabi-v7a/libcri_ware_unity.so game/decoded/tekken/assets >"$OUT/critest.log" 2>&1
echo "rc=$?"
grep -aE 'ACF|criAtomExAcb_|criAtomExPlayer_|no-track|buffer-queue callback|RegisterCallback|CRITEST_DONE' "$OUT/critest.log" | head -40
