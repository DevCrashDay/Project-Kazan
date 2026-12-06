#!/system/bin/sh
# scan the 4 GB guest arena in 64 MB chunks; print chunk index + matches
PID=$(pidof eu.bandainamcoent.tekkenmobile)
R=$(cat /proc/$PID/maps | while read range perms rest; do s=$((0x${range%-*})); e=$((0x${range#*-})); [ $((e-s)) -eq 4294967296 ] && echo $range; done | head -1)
start=$((0x${R%-*}))
C=/data/local/tmp/arena_chunk.bin
i=0
while [ $i -lt 64 ]; do
  dd if=/proc/$PID/mem of=$C bs=65536 skip=$(( (start + i*67108864) / 65536 )) count=1024 2>/dev/null
  for w in "$@"; do
    grep -aoE "$w" $C | sort -u | head -50 | sed "s|^|$i: |"
  done
  i=$((i+1))
done
