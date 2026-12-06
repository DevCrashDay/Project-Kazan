#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Round 141: build the aarch64 APK in a PRIVATE work dir.
#
# build-apk.sh hardcodes WORK=$HOME/work/apk, which is the x86 emulator build's
# staging area; two builds into the same directory race and clobber each other's
# lib/ contents. This variant is the same script with WORK=$HOME/work/apk-arm64
# and it stages the signed APK at port64/armhost/apk/out/armhost-arm64.apk so the
# x86 artifact (out/armhost.apk) is never touched.
#
#   ARMHOST_ABI=arm64 ARMHOST_DATA=1 bash port64/armhost/wsl/build-apk-arm64.sh
set -eux
SDK=/opt/android-sdk
BT="$SDK/build-tools/34.0.0"
PLATFORM="$SDK/platforms/android-34/android.jar"
REPO=$KAZAN_ROOT
APKDIR="$REPO/port64/armhost/apk"
PRE="$REPO/port64/armhost/prebuilt/android-arm64"
PRE_X86="$REPO/port64/armhost/prebuilt/android-x86_64"
NDK="$HOME/ndk/android-ndk-r27c"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
WORK="$HOME/work/apk-arm64"
KS="$HOME/work/debug.keystore"
# The game's Data directory is ~330 MB and does not change between builds, so it
# is staged once here and hard-linked into each APK build.
DATACACHE="$HOME/work/asset-cache"
ABI="${ARMHOST_ABI:-arm64}"

rm -rf "$WORK"
mkdir -p "$WORK/gen" "$WORK/classes" "$WORK/assets" "$WORK/lib/arm64-v8a" \
         "$WORK/stage" "$WORK/dex"

# The original 32-bit libraries ship as assets: the package manager would reject
# them under lib/, because the device has no 32-bit ABI.
cp "$REPO/game/decoded/tekken/lib/armeabi-v7a/libBattleCore.so" "$WORK/assets/"
cp "$REPO/game/decoded/tekken/lib/armeabi-v7a/libmain.so" "$WORK/assets/"
cp "$REPO/game/decoded/tekken/lib/armeabi-v7a/libunity.so" "$WORK/assets/"
# Every 32-bit library the engine may dlopen *by name*. libmono is the Mono
# runtime itself: without it the player stops before it ever creates a
# GfxDevice, shows its "failed" dialog and waits for a UI that never comes.
mkdir -p "$WORK/assets/libs"
cp "$REPO"/my_game/lib/armeabi-v7a/*.so "$WORK/assets/libs/"

# The game's own Java, so the proxy can load UnityPlayer from it.
cp "$APKDIR/dex/classes.dex" "$WORK/assets/"
cp "$APKDIR/dex/classes2.dex" "$WORK/assets/"

# Unity's player reads bin/Data/boot.config (and the rest of its data) through
# the AssetManager, so a test APK without it fails inside initJni. ARMHOST_DATA=1
# includes the game's whole Data directory (about 330 MB).
if [ "${ARMHOST_DATA:-0}" = "1" ]; then
  mkdir -p "$WORK/assets/bin"
  if [ ! -d "$DATACACHE/Data" ]; then
    mkdir -p "$DATACACHE"
    cp -r "$REPO/game/decoded/tekken/assets/bin/Data" "$DATACACHE/"
  fi
  cp -al "$DATACACHE/Data" "$WORK/assets/bin/" 2>/dev/null || \
    cp -r "$DATACACHE/Data" "$WORK/assets/bin/"
  echo "assets/bin/Data: $(du -sh "$WORK/assets/bin/Data" | cut -f1)"
fi

# A 32-bit ARM test library that calls EGL through the runtime's thunks.
"$TC/armv7a-linux-androideabi21-clang" -shared -fPIC -O2 \
  -o "$WORK/assets/libegltest.so" "$REPO/port64/armhost/guesttest/egltest.c"

# The aarch64 runtime: libarmhost.so and the real aarch64 libunicorn.so.
if [ "$ABI" = "x86_64" ]; then
  echo "this variant is for ARMHOST_ABI=arm64 (got $ABI)" >&2
  exit 2
fi
cp "$PRE/libarmhost.so" "$PRE/libunicorn.so" "$WORK/lib/arm64-v8a/"
"$TC/aarch64-linux-android21-clang" -shared -fPIC -O2 \
  -o "$WORK/lib/arm64-v8a/libmain.so" "$APKDIR/jni/stub_main.c"
# Keep an x86_64 copy as well so the same APK can be smoke-tested on the
# emulator; a phone picks arm64-v8a by ABI and ignores this directory.
if [ -d "$PRE_X86" ]; then
  mkdir -p "$WORK/lib/x86_64"
  cp "$PRE_X86/"*.so "$WORK/lib/x86_64/"
  "$TC/x86_64-linux-android21-clang" -shared -fPIC -O2 \
    -o "$WORK/lib/x86_64/libmain.so" "$APKDIR/jni/stub_main.c"
fi
# UnityPlayer's static initialiser calls System.loadLibrary("main"); the real
# 32-bit libmain cannot satisfy that here, so libmain.so above is a stub.

"$BT/aapt2" link -o "$WORK/base.apk" \
  -I "$PLATFORM" \
  --manifest "$APKDIR/AndroidManifest.xml" \
  -A "$WORK/assets" \
  --java "$WORK/gen"

javac -source 8 -target 8 -nowarn -classpath "$PLATFORM" -d "$WORK/classes" \
  "$APKDIR/src/com/kzn/armhost/MainActivity.java" \
  "$APKDIR/src/com/kzn/armhost/UnityActivity.java" \
  "$APKDIR/src/com/kzn/armhost/ProxyActivity.java"
"$BT/d8" --lib "$PLATFORM" --min-api 21 --output "$WORK/dex" \
  "$WORK"/classes/com/kzn/armhost/*.class

cd "$WORK"
cp base.apk stage/armhost.apk
zip -q -j stage/armhost.apk dex/classes.dex
mkdir -p stage/lib
cp -r lib/* stage/lib/
(cd stage && zip -q -r armhost.apk lib)

"$BT/zipalign" -f -p 4 stage/armhost.apk stage/aligned.apk

if [ ! -f "$KS" ]; then
  keytool -genkeypair -keystore "$KS" -alias a \
    -storepass android -keypass android -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=armhost, OU=test, O=test, L=test, S=test, C=US" >/dev/null 2>&1
fi

"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android \
  --key-pass pass:android --out "$WORK/armhost.apk" stage/aligned.apk
"$BT/apksigner" verify --print-certs "$WORK/armhost.apk" | head -2

# Stage the aarch64 artifact next to the x86 one without overwriting it.
cp "$WORK/armhost.apk" "$REPO/port64/armhost/apk/out/armhost-arm64.apk"
ls -l "$WORK/armhost.apk" "$REPO/port64/armhost/apk/out/armhost-arm64.apk"
sha256sum "$REPO/port64/armhost/apk/out/armhost-arm64.apk"
echo "APK_ARM64_OK $REPO/port64/armhost/apk/out/armhost-arm64.apk"
