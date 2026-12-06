#!/usr/bin/env bash
KAZAN_ROOT="${KAZAN_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
# port64: build the 64-bit game APK from the game's OWN decoded project (my_game: manifest, resources,
# smali of every plugin - so baked-in resource IDs stay valid) with these swaps:
#   * smali com/unity3d/player (2017.4.1 player Java)  -> unity-classes.jar of the 2017.4.40 export
#   * AppGuard proxy activities as superclasses         -> plain Activity / FragmentActivity
#   * lib/armeabi-v7a (Mono)                             -> IL2CPP export libs + port64/scripts/natives/<abi>
#   * assets/bin/Data                                    -> converted data (convert_data.py) + IL2CPP Managed/
# Usage: build-game.sh <export-dir> <out.apk> [abi-list]   (env: DATA, KS, KS_PASS, KS_ALIAS, VERSION_CODE)
set -euo pipefail
EXP="$1"; OUTAPK="$2"; ABIS="${3:-arm64-v8a armeabi-v7a}"
R=$KAZAN_ROOT
GAME="${GAME:-$R/game/decoded/tekken}"   # decoded client project (online client: VS/news/patches/co-op/accounts)
DATA="${DATA:-$R/port64/unity/data40}"
PORT=$R/port64/scripts
APKTOOL=$R/toolchain/apktool_3.0.3.jar
SDK=/opt/android-sdk; BT=$SDK/build-tools/34.0.0; PLATFORM=$SDK/platforms/android-34/android.jar
KS="${KS:-$HOME/work/debug.keystore}"; KS_PASS="${KS_PASS:-android}"
W=$HOME/work/port64/$(basename "$OUTAPK" .apk); rm -rf "$W"; mkdir -p "$W"/{dex,stage}
M="$EXP/src/main"

echo "[1] decoded project (no assets/lib/old player)"
mkdir -p "$W/src"
for d in AndroidManifest.xml apktool.yml res smali smali_classes2 unknown original; do cp -r "$GAME/$d" "$W/src/"; done
rm -rf "$W/src/smali/com/unity3d/player" "$W/src/original/META-INF"
# apktool.yml lists every asset under doNotCompress; assets are added later, so that is harmless.
grep -rlE "Lcom/inca/security/Proxy/AppGuardProxy(Fragment)?Activity;" "$W/src/smali" "$W/src/smali_classes2" --include=*.smali \
  | grep -v "/com/inca/" | while read -r f; do
    sed -i -e 's#Lcom/inca/security/Proxy/AppGuardProxyActivity;#Landroid/app/Activity;#g' \
           -e 's#Lcom/inca/security/Proxy/AppGuardProxyFragmentActivity;#Landroid/support/v4/app/FragmentActivity;#g' "$f"; done
left=$(grep -rlE "Lcom/inca/" "$W/src/smali" "$W/src/smali_classes2" --include=*.smali | grep -v "/com/inca/" | wc -l || true)
[ "$left" = 0 ] || { echo "AppGuard references left in $left files"; exit 1; }
# Android 16: old interfaces gained default methods (ServiceConnection.<IBinderSession> is
# the one that crashes at startup). Unity's JNIBridge forwards every proxy call to C# and
# throws NoSuchMethodError when C# has no matching method; the patched handler runs the
# interface default method instead. See PORT64.md section 7.
cp "$PORT/patches/JNIBridge-a.smali" "$W/src/smali/bitter/jnibridge/JNIBridge\$a.smali"
# The CRI shim needs a JavaVM (its emulator's AudioTrack bridge uses JNI). A C#
# DllImport is a plain dlopen, which does not call JNI_OnLoad, so the library is
# loaded once from Java first. This also makes a load failure visible as an
# UnsatisfiedLinkError instead of a silent DllNotFoundException. BattleCore is loaded the same way:
# its JNI_OnLoad gives the recompiled engine a JavaVM for Local VS (bcrecomp rt/port64_jni.c).
ACT="$W/src/smali/eu/bandainamcoent/tekkenmobile/UnityPlayerActivity.smali"
if [ -f "$ACT" ]; then
  python3 - "$ACT" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if 'cri_ware_unity' not in s:
    block = '''# direct methods
.method static constructor <clinit>()V
    .locals 1

    const-string v0, "cri_ware_unity"

    invoke-static {v0}, Ljava/lang/System;->loadLibrary(Ljava/lang/String;)V

    const-string v0, "BattleCore"

    invoke-static {v0}, Ljava/lang/System;->loadLibrary(Ljava/lang/String;)V

    return-void
.end method
'''
    s = s.replace("# direct methods\n", block, 1)
    open(p, 'w').write(s)
    print("injected loadLibrary(cri_ware_unity, BattleCore) into UnityPlayerActivity")
PY
fi
BID=$(grep -o 'unity.build-id" android:value="[^"]*' "$M/AndroidManifest.xml" | sed 's/.*value="//')
sed -i -E "s#(unity.build-id\" android:value=\")[^\"]*#\1$BID#" "$W/src/AndroidManifest.xml"
# the 2017.4.40 UnityPlayer reads R.string.game_view_content_description (by name); 2017.4.1 had none
grep -q 'name="game_view_content_description"' "$W/src/res/values/strings.xml" || \
  sed -i 's#</resources>#    <string name="game_view_content_description">Game view</string>\n</resources>#' "$W/src/res/values/strings.xml"
if [ -n "${VERSION_CODE:-}" ]; then sed -i -E "s/versionCode: .*/versionCode: $VERSION_CODE/" "$W/src/apktool.yml"; fi

echo "[2] apktool b"
java -jar "$APKTOOL" b -f "$W/src" -o "$W/base.apk" >"$W/apktool.log" 2>&1 || { tail -30 "$W/apktool.log"; exit 1; }
n=$(unzip -l "$W/base.apk" | grep -cE " classes[0-9]*\.dex$")

echo "[3] 2017.4.40 player Java -> classes$((n+1)).dex"
"$BT/d8" --lib "$PLATFORM" --min-api 21 --output "$W/dex" "$EXP/libs/unity-classes.jar"
mv "$W/dex/classes.dex" "$W/dex/classes$((n+1)).dex"

echo "[4] stage assets + libs"
S="$W/stage"; mkdir -p "$S/assets" "$S/lib"
for a in "$GAME"/assets/*; do b=$(basename "$a"); case "$b" in appguard|bin) ;; *) cp -r "$a" "$S/assets/";; esac; done
mkdir -p "$S/assets/bin/Data"
cp -r "$DATA"/. "$S/assets/bin/Data/"
cp -r "$M/assets/bin/Data/Managed" "$S/assets/bin/Data/"
rm -f "$S/assets/bin/Data/Managed"/SymbolMap-*
cp "$M/assets/bin/Data/unity default resources" "$S/assets/bin/Data/"
for abi in $ABIS; do
  mkdir -p "$S/lib/$abi"; cp "$M/jniLibs/$abi"/*.so "$S/lib/$abi/"
  [ -d "$PORT/natives/$abi" ] && cp "$PORT/natives/$abi"/*.so "$S/lib/$abi/" || true
done

echo "[5] zip, align, sign"
cp "$W/base.apk" "$W/u.apk"
zip -q -d "$W/u.apk" 'assets/*' 'lib/*' 'META-INF/*' 2>/dev/null || true
(cd "$W/dex" && zip -q "$W/u.apk" classes*.dex)
(cd "$S" && zip -q -0 -r "$W/u.apk" assets lib)
"$BT/zipalign" -f -p 4 "$W/u.apk" "$W/aligned.apk"
"$BT/apksigner" sign --ks "$KS" --ks-pass "pass:$KS_PASS" --key-pass "pass:$KS_PASS" ${KS_ALIAS:+--ks-key-alias "$KS_ALIAS"} \
  --out "$OUTAPK" "$W/aligned.apk"
ls -l "$OUTAPK"; unzip -l "$OUTAPK" | grep -E "classes[0-9]*\.dex|lib/" | head -20
echo "APK_OK $OUTAPK"