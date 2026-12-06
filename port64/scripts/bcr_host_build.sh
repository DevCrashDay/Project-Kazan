#!/usr/bin/env bash
# Rebuild bcrecomp host (x86_64) lib + test driver with limited parallelism (avoids OOM kills).
set -u
B=/tmp/bcrecomp_build
cd $B
CF="-O1 -fPIC -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -fno-strict-aliasing -I$B/src"
ls src/*.c | xargs -P 4 -I{} sh -c 'o=obj_host/$(basename {} .c).o; [ -s "$o" ] || gcc '"$CF"' -c {} -o "$o" || echo "FAIL {}"'
ls obj_host | wc -l
objs=$(ls obj_host/*.o | grep -v test_driver)
gcc -shared -o libBattleCore.so $objs -pthread -lz -lm && gcc -O1 obj_host/test_driver.o libBattleCore.so -Wl,-rpath,$B -pthread -lz -lm -o bcrecomp_test && echo LINKED
