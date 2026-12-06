#!/bin/sh
# Cloud/Linux test build: Unicorn from the Python wheel (pip install unicorn), JNI from the local JDK.
set -e
cd "$(dirname "$0")"
UC=$(python3 -c "import unicorn,os;print(os.path.dirname(unicorn.__file__))")
JH=${JAVA_HOME:-$(dirname "$(dirname "$(readlink -f "$(which javac)")")")}
clang --target=armv7a-linux-androideabi21 -mthumb -O2 -fPIC -shared -nostdlib -fuse-ld=lld \
  -fstack-protector-all -Wl,-soname,libBattleCore.so -Wno-incompatible-library-redeclaration \
  -o test/libsample.so test/sample.c
CFLAGS="-O2 -Wall -Wextra -Wno-unused-parameter -I$UC/include -I$JH/include -I$JH/include/linux"
cc $CFLAGS -o test/host_test test/host_test.c arm32emu.c "$UC/lib/libunicorn.so.2" -lm -Wl,-rpath,"$UC/lib"
cc $CFLAGS -shared -fPIC -o test/libjvmshim.so test/jvm_shim.c arm32emu.c jni_bridge.c "$UC/lib/libunicorn.so.2" -lm -Wl,-rpath,"$UC/lib"
echo "== host test"; ./test/host_test test/libsample.so
echo "== JVM test"
mkdir -p test/classes
javac -d test/classes test/java/com/ext/networkplugin/NetworkManager.java
java -cp test/classes com.ext.networkplugin.NetworkManager "$PWD/test/libjvmshim.so" "$PWD/test/libsample.so"

echo "== generated shim"
python3 gen_shim.py test/spec.json > test/shim_exports.inc
mkdir -p test/shim
cc $CFLAGS -Itest -shared -fPIC -fvisibility=hidden -o test/shim/libBattleCore.so shim_main.c arm32emu.c jni_bridge.c \
  "$UC/lib/libunicorn.so.2" -lm -lpthread -ldl -Wl,-rpath,"$UC/lib"
cp test/libsample.so test/shim/libBattleCore_arm32.so
cc -O2 -o test/shim_c_test test/shim_c_test.c -ldl
./test/shim_c_test "$PWD/test/shim/libBattleCore.so"
javac -d test/classes test/java/com/ext/networkplugin/*.java
java -cp test/classes com.ext.networkplugin.GenTest "$PWD/test/shim/libBattleCore.so"
