#!/system/bin/sh
# dump the 4 GB guest arena in 64 MB chunks to /data/local/tmp/ar_<i>.bin (only chunks 0..N)
PID=$(pidof eu.bandainamcoent.tekkenmobile)
R=$(cat /proc/$PID/maps | while read range perms rest; do s=$((0x${range%-*})); e=$((0x${range#*-})); [ $((e-s)) -eq 4294967296 ] && echo $range; done | head -1)
start=$((0x${R%-*}))
echo "arena $R"
for i in $@; do
  dd if=/proc/$PID/mem of=/sdcard/ar_$i.bin bs=65536 skip=$(( (start + i*67108864) / 65536 )) count=1024 2>/dev/null
done
