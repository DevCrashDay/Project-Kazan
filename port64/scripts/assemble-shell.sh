#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
# port64 Phase 2 test APK: Unity 2017.4.40 IL2CPP export (Java shell, manifest, libs, IL2CPP metadata)
# + the game's ORIGINAL assets/bin/Data (no Managed DLLs) + the game's other assets (CRI banks, offline data).
# Usage: assemble-shell.sh <export-dir (contains src/main, libs)> <out.apk> [abi-list e.g. "arm64-v8a"]
set -euo pipefail
EXP="$1"; OUTAPK="$2"; ABIS="${3:-arm64-v8a armeabi-v7a}"
GAME=$KAZAN_ROOT/game/decoded/tekken
DATA="${DATA:-$KAZAN_ROOT/port64/unity/data40}"   # converted 2017.4.40 player data (convert_data.py)
PORT=$KAZAN_ROOT/port64/scripts
SDK=/opt/android-sdk; BT=$SDK/build-tools/34.0.0; PLATFORM=$SDK/platforms/android-34/android.jar
KS="$HOME/work/debug.keystore"
W=$HOME/work/port64/$(basename "$OUTAPK" .apk); rm -rf "$W"; mkdir -p "$W"/{classes,dex,res,stage}
cp -r "$EXP" "$W/exp"; EXP="$W/exp"; M="$EXP/src/main"

echo "[1] java -> dex"
javac -source 8 -target 8 -nowarn -classpath "$PLATFORM:$EXP/libs/unity-classes.jar" -d "$W/classes" $(find "$M/java" -name '*.java')
"$BT/d8" --lib "$PLATFORM" --min-api 21 --output "$W/dex" $(find "$W/classes" -name '*.class') "$EXP/libs/unity-classes.jar"

echo "[2] resources + manifest"
"$BT/aapt2" compile --dir "$M/res" -o "$W/res/res.zip"
"$BT/aapt2" link -o "$W/base.apk" -I "$PLATFORM" --manifest "$M/AndroidManifest.xml" \
  --min-sdk-version 21 --target-sdk-version 30 --version-code 498081 --version-name 1.5-arm64 "$W/res/res.zip"

echo "[3] stage assets + libs"
S="$W/stage"; mkdir -p "$S/assets" "$S/lib"
# game's assets except AppGuard payload and the Mono Data dir
for a in "$GAME"/assets/*; do b=$(basename "$a"); case "$b" in appguard|bin) ;; *) cp -r "$a" "$S/assets/";; esac; done
mkdir -p "$S/assets/bin/Data"
cp -r "$DATA"/. "$S/assets/bin/Data/"
# IL2CPP side: Managed/{Metadata,Resources,etc}, plus the engine's own builtin resources for this player version
cp -r "$M/assets/bin/Data/Managed" "$S/assets/bin/Data/"
rm -f "$S/assets/bin/Data/Managed"/SymbolMap-*
[ -n "${GAME_DEFAULTRES:-}" ] || cp "$M/assets/bin/Data/unity default resources" "$S/assets/bin/Data/"
# Resources/unity_builtin_extra is project-specific: keep the game's (converted) copy
for abi in $ABIS; do
  mkdir -p "$S/lib/$abi"; cp "$M/jniLibs/$abi"/*.so "$S/lib/$abi/"
  [ -d "$PORT/natives/$abi" ] && cp "$PORT/natives/$abi"/*.so "$S/lib/$abi/" || true
done

echo "[4] zip (assets + libs stored uncompressed)"
cp "$W/base.apk" "$W/u.apk"
(cd "$W/dex" && zip -q "$W/u.apk" classes*.dex)
(cd "$S" && zip -q -0 -r "$W/u.apk" assets lib)
"$BT/zipalign" -f -p 4 "$W/u.apk" "$W/aligned.apk"
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android --out "$OUTAPK" "$W/aligned.apk"
ls -l "$OUTAPK"; unzip -l "$OUTAPK" | tail -1
echo "APK_OK $OUTAPK"
