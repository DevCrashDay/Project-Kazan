#!/system/bin/sh
PID=$(pidof eu.bandainamcoent.tekkenmobile)
CHUNK=/data/local/tmp/scan_chunk.bin
n=0
grep rw /proc/$PID/maps | while read range perms offset dev inode path; do
  case "$path" in /dev/*|/system/*|/data/*) continue ;; esac
  start=$((0x${range%-*})); end=$((0x${range#*-})); size=$((end - start))
  [ "$size" -gt 1073741824 ] && continue
  dd if=/proc/$PID/mem of=$CHUNK bs=4096 skip=$((start / 4096)) count=$((size / 4096)) 2>/dev/null || continue
  for w in "$@"; do
    c=$(grep -ac "$w" $CHUNK)
    [ "$c" != "0" ] && echo "$range $size $w $c"
  done
done
