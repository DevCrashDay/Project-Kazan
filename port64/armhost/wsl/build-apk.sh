#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
# Assemble, align and sign the armhost test APK with the SDK in WSL.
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
WORK="$HOME/work/apk"
KS="$HOME/work/debug.keystore"
# The game's Data directory is ~330 MB and does not change between builds, so it
# is staged once here and hard-linked into each APK build.
DATACACHE="$HOME/work/asset-cache"
ABI="${ARMHOST_ABI:-all}"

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

# Round 147: the game's *streaming* assets, i.e. everything that lives directly
# in assets/ next to bin/. SoundFileExtracter requests
#
#     Application.streamingAssetsPath + "/" + file
#   = jar:file:///data/app/.../base.apk!/assets/TF_sound_v1.acf
#
# for 35 files (the CRI .acf, the rm_*.acb/awb banks, se_*.acb, the .dat) and a
# Unity jar: WWW turns a missing entry into "404 Not Found" - which is exactly
# what round 146 counted 35 times. Only assets/bin/Data used to be copied, so
# none of them were in the test APK. aapt2 would put a directory there; these
# are files, so copy them (and keep any subdirectory that is not bin, which the
# offline patch's assets/tekkenoffline needs, out of this build - it is 700 MB).
mkdir -p "$WORK/assets"
if [ -d "$REPO/game/decoded/tekken/assets" ]; then
  find "$REPO/game/decoded/tekken/assets" -maxdepth 1 -type f -exec cp {} "$WORK/assets/" \;
  echo "streaming assets: $(find "$WORK/assets" -maxdepth 1 -type f | wc -l) files"
  # Round 211: the offline backend's metadata lives in assets/tekkenoffline/meta
  # (76 files, 28.4 MB). The whole tekkenoffline tree is 745 MB and round 147
  # deliberately left it out for that reason - but the meta/ subset is what
  # "meta table missing: Levels" is about, so ship just that.
  if [ -d "$REPO/game/decoded/tekken/assets/tekkenoffline/meta" ]; then
    mkdir -p "$WORK/assets/tekkenoffline"
    cp -r "$REPO/game/decoded/tekken/assets/tekkenoffline/meta" "$WORK/assets/tekkenoffline/"
    # Round 289: TekkenOffline.Meta::CatalogText() reads
    # assets/tekkenoffline/catalog.json, and Meta::Item() is what Grants::GrantInto
    # consults - without it every grant logs "grant: unknown item" (round 287/288).
    # The file is 2.6 MB and bundles.json 16 KB, so ship them alongside meta/.
    for f in catalog.json bundles.json; do
      if [ -f "$REPO/game/decoded/tekken/assets/tekkenoffline/$f" ]; then
        cp "$REPO/game/decoded/tekken/assets/tekkenoffline/$f" "$WORK/assets/tekkenoffline/"
      fi
    done
    echo "offline meta: $(find "$WORK/assets/tekkenoffline" -type f | wc -l) files"
  fi
fi

# Unity's player reads bin/Data/boot.config (and the rest of its data) through
# the AssetManager, so a test APK without it fails inside initJni. ARMHOST_DATA=1
# includes the game's whole Data directory (about 330 MB).
if [ "${ARMHOST_DATA:-0}" = "1" ]; then
  mkdir -p "$WORK/assets/bin"
  if [ ! -d "$DATACACHE/Data" ]; then
    mkdir -p "$DATACACHE"
    cp -r "$REPO/game/decoded/tekken/assets/bin/Data" "$DATACACHE/"
  fi
  # The cache is a hard-link source, so a managed assembly patched in place in
  # my_game (round 157b patched Assembly-CSharp.dll and TekkenOnline.dll) would
  # otherwise never reach the APK: the cache keeps the first copy for ever.
  # Refresh the managed tree whenever the source is newer than the cached copy.
  SRC_MAN="$REPO/game/decoded/tekken/assets/bin/Data/Managed"
  DST_MAN="$DATACACHE/Data/Managed"
  if [ -d "$SRC_MAN" ] && [ -d "$DST_MAN" ]; then
    newest_src=$(ls -t "$SRC_MAN"/*.dll 2>/dev/null | head -1)
    if [ -n "$newest_src" ] && [ "$newest_src" -nt "$DST_MAN/Assembly-CSharp.dll" ]; then
      rm -rf "$DST_MAN"
      cp -r "$SRC_MAN" "$DST_MAN"
      echo "asset cache: refreshed Managed/ ($(du -sh "$DST_MAN" | cut -f1))"
    fi
  fi
  cp -al "$DATACACHE/Data" "$WORK/assets/bin/" 2>/dev/null || \
    cp -r "$DATACACHE/Data" "$WORK/assets/bin/"
  echo "assets/bin/Data: $(du -sh "$WORK/assets/bin/Data" | cut -f1)"
fi

# A 32-bit ARM test library that calls EGL through the runtime's thunks.
"$TC/armv7a-linux-androideabi21-clang" -shared -fPIC -O2 \
  -o "$WORK/assets/libegltest.so" "$REPO/port64/armhost/guesttest/egltest.c"

# Which runtime to ship. ARMHOST_ABI=x86_64 produces a test APK whose only
# native code is x86_64, so it runs natively on an x86 emulator host instead of
# through that host's ARM translator.
if [ "$ABI" = "x86_64" ]; then
  # Round 181: ship the x86_64 test libraries under lib/x86_64 - the ABI they
  # actually are. lib/arm64-v8a only worked on BlueStacks; on LDPlayer9 (API 28,
  # arm64 native bridge enabled) Android routes that directory through Houdini,
  # Java_com_unity3d_player_NativeLoader_load is never found, nativeBind returns
  # -1 and no frame is produced.
  mkdir -p "$WORK/lib/x86_64"
  cp "$PRE_X86/"*.so "$WORK/lib/x86_64/"
  "$TC/x86_64-linux-android21-clang" -shared -fPIC -O2 \
    -o "$WORK/lib/x86_64/libmain.so" "$APKDIR/jni/stub_main.c"
else
  cp "$PRE/libarmhost.so" "$PRE/libunicorn.so" "$WORK/lib/arm64-v8a/"
  "$TC/aarch64-linux-android21-clang" -shared -fPIC -O2 \
    -o "$WORK/lib/arm64-v8a/libmain.so" "$APKDIR/jni/stub_main.c"
  if [ -d "$PRE_X86" ]; then
    mkdir -p "$WORK/lib/x86_64"
    cp "$PRE_X86/"*.so "$WORK/lib/x86_64/"
    "$TC/x86_64-linux-android21-clang" -shared -fPIC -O2 \
      -o "$WORK/lib/x86_64/libmain.so" "$APKDIR/jni/stub_main.c"
  fi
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
ls -l "$WORK/armhost.apk"
echo "APK_OK $WORK/armhost.apk"
