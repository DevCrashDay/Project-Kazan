#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# HLE (CRIHLE=1) vs emulated (CRIHLE=0) PCM on one bank, paced sink, aligned at onset. Build first: build.sh
# Usage (WSL): bash port64/scripts/cri_emu/pcmtest.sh rm_Bgm_menu   [PLAY=ms]
# HLE vs emulated PCM for one ACB/AWB pair: pcmtest.sh <name>
set -u
REPO=$KAZAN_ROOT
O=$HOME/work/pcmtest; mkdir -p $O
N=$1
cd $REPO
for mode in 0 1; do
  CRI_PCM_PACE=1 CRI_PLAY_MS=${PLAY:-10000} CRIHLE=$mode CRI_ACB=$N.acb CRI_AWB=$N.awb CRI_PCM_OUT=$O/$N.$mode.pcm timeout 300 $HOME/work/build/critest game/decoded/tekken/lib/armeabi-v7a/libcri_ware_unity.so game/decoded/tekken/assets > $O/$N.$mode.log 2>&1
done
grep -a "crihle: calls" $O/$N.1.log | tail -1
python3 $REPO/port64/scripts/cri_emu/pcmcmp.py $O/$N.0.pcm $O/$N.1.pcm
