# Building Project Kazan from source

This is how the original Tekken Mobile 1.5 APK becomes the Project Kazan APK, and how that APK
becomes a `.kzp` patch. You only need this if you want to change the client. To just play, use the
patcher from the release (see `README.md`).

**Status of this guide:** every script listed here was used to build the 1.0 release. The whole
chain has not yet been run from scratch on a clean machine from this repository, so expect to
fix small environment differences (tool versions, paths). Scripts find the repository root from
their own location; shell scripts also accept `KAZAN_ROOT`, and the NDK is expected in
`~/ndk/android-ndk-r27c` inside WSL.

## Two routes

| Route | Result | Effort |
|---|---|---|
| **32-bit** (`client/build-32.ps1`) | armeabi-v7a only, original Mono runtime | minutes; good for changing the online client, the IL patches or game data |
| **64-bit** (`port64/`) | arm64-v8a + armeabi-v7a, IL2CPP rebuild (the release build) | hours; needs Unity 2017.4.40f1 and WSL |

Both start from the same decoded game tree, `game/decoded/tekken`.

## What you need

Windows 10/11 with:

- Java 8+ and [apktool](https://apktool.org) 3.0.3 → `toolchain/apktool_3.0.3.jar`
- .NET Framework 4 `csc.exe` (ships with Windows), [dnlib](https://github.com/0xd4d/dnlib) →
  `toolchain/dnlib/dnlib.dll`, [Mono.Cecil](https://github.com/jbevain/cecil) (net40 build) →
  `toolchain/cecil/lib/net40/Mono.Cecil.dll`
- Python 3.10+ (64-bit route: also `capstone` for `lift.py`)
- Android build-tools 34 (`zipalign`, `apksigner`, `aapt`)
- Your own signing key (`keytool -genkeypair ...`). Builds signed with a different key than the
  official one cannot update an installed official build, and the reverse.

64-bit route additionally:

- Unity **2017.4.40f1** with Android/IL2CPP support, Android NDK **r13b** for Unity
  (`toolchain/ndk/android-ndk-r13b`, or set `KAZAN_NDK_R13B`)
- WSL2 (Ubuntu) with NDK **r27c** in `~/ndk/android-ndk-r27c`, Android SDK build-tools 34 in
  `/opt/android-sdk/build-tools/34.0.0`, `zip`/`unzip`
- [Unicorn](https://github.com/unicorn-engine/unicorn) 2.0.1 built for android-arm64 in
  `~/work/unicorn` with `port64/armhost/wsl/unicorn-tb-size.patch` applied (used by the CRI shim)

`game/`, `toolchain/`, `signing/` and all build output are git-ignored.

## 1. Decode the original APK

```powershell
java -jar toolchain\apktool_3.0.3.jar d my_game.apk -o game\decoded\tekken
copy my_game.apk game\original\my_game.apk
```

## 2. Client changes on the decoded tree

| Change | Source | How it is applied |
|---|---|---|
| Online client `TekkenOnline.dll` (server calls, accounts, cloud saves, VS, news, data patches, co-op, Server button) | `client/online/*.cs` | `client/online/compile.ps1` → copy into `assets/bin/Data/Managed/` |
| Cloud.On redirect in `TekkenOffline.dll` | `client/patchers/Patch.cs` | dnlib patcher, run once on the original DLL |
| Data-patch hook `Apk.ReadBytes` | `client/online/hook_apk.ps1` | Cecil, idempotent |
| Cloud-save hooks in `TekkenOffline.State` | `client/online/hook_state.ps1` | Cecil, idempotent |
| Dojo list fix in `Assembly-CSharp.dll` | `client/patchers/clientpatch/PatchClient.cs` | dnlib patcher |
| Co-op hooks H1–H5 in `Assembly-CSharp.dll` | `client/patchers/coop/` | `build.ps1` builds `PatchCoop.exe`; see its README |
| Online VS (replaces the Bluetooth plugin) | `client/smali-networkplugin/*.smali` | copy to `smali/com/ext/networkplugin/`, delete `AcceptThread`, `BluetoothReceiver`, `ClientThread`, `ReceiverThread`, `SendThread` (keep `BufferWithSize`) |
| Summer Eliza + event art | `content/custom/` | build the bundles, then `python content/custom/apply_custom.py` (`--check` lists differences) |

The built-in server address is `Online.DefaultUrl` in `client/online/Online.cs` and the host
constant in `client/smali-networkplugin/VsLink.smali`. Change both if you build for your own server.
Raise `Online.ClientBuild` for every release, so the server's update notice can target it.

## 3a. 32-bit APK

```powershell
powershell -ExecutionPolicy Bypass -File client\build-32.ps1 -Out releases\test.apk
```

## 3b. 64-bit APK (release route)

Details and the reasoning behind each piece are in the script headers.

1. **Unity project.** Put the game's managed DLLs from the decoded tree (plus `TekkenOnline.dll`)
   into `port64/unity/New Unity Project/Assets/Plugins/Game/` (BCL and `UnityEngine*` excluded),
   then export with IL2CPP:
   `powershell -ExecutionPolicy Bypass -File port64\scripts\unity-export.ps1 -Name export1`.
   `port64/scripts/patch-guest-ptrs-v7.ps1` and `patch-bc-callbacks.ps1` adjust `BattleCoreCL.dll`
   for the recompiled engine.
2. **Game data.** `python port64/scripts/convert_data.py <decoded>/assets/bin/Data <out> <export's globalgamemanagers>`
   converts the 2017.4.1 player data for the 2017.4.40 player (the release used an output dir
   with GPU skinning switched on in `globalgamemanagers`, see `perf_ggm.py`).
3. **Fight engine (`libBattleCore.so`, arm32 → arm64).** `python port64/bcrecomp/lift.py`, then
   `wsl bash port64/scripts/bcr_build.sh`, then `python port64/bcrecomp/verify_vs_unicorn.py`.
   Must be built with `-ffp-contract=off` (the script does), or 64-bit and 32-bit players desync;
   `port64/bcrecomp/check_no_fma.sh` checks it.
4. **Audio (`libcri_ware_unity.so`).** The original 32-bit CRI library runs inside the armhost
   emulator (`port64/armhost/host/src`). Its hot functions are statically recompiled first:
   ```
   python port64/scripts/cri_emu/hle/lift_cri.py --out port64/scripts/cri_emu/hle/cri_hle_gen.c \
     0x12c2c4 0x12d5bc 0x12d7b0 0xec198 0xec2bc 0xec424 0xec694 0xf98b8 0xf9bdc 0x829c8 0xc5e38 0xc70ec \
     0xc708c 0x12b814 0xc7504 0xc7248 0xec72c 0xd9670 0xd9b54 0xd9eec 0x832e8 0x12aa78 0x12aad0
   ```
   then `wsl bash port64/scripts/cri_emu/build-shim.sh`.
5. **Memory layout fix (`libp64m.so` + patched `libunity.so`).** `wsl bash port64/scripts/p64m/build.sh <export's arm64 libunity.so>`.
6. **APK.** The native outputs land in `port64/scripts/natives/<abi>/`. Then, in WSL:
   ```
   DATA=<converted data dir> KS=<your.jks> KS_ALIAS=<alias> KS_PASS=<password> \
     bash port64/scripts/build-release.sh "<repo>/port64/unity/export1/New Unity Project" <out.apk> "arm64-v8a armeabi-v7a" 498140
   ```
   For the 32-bit slice, copy the original `libBattleCore.so` and `libcri_ware_unity.so` from the
   decoded tree into `port64/scripts/natives/armeabi-v7a/`.
   Fast iteration: `replace-lib.sh` / `replace-managed.sh` swap one library or the managed code in an existing APK.

## 4. Make a patch

```
python patcher/make_patch.py game/original/my_game.apk <your.apk> MyBuild.kzp \
  --title "My build" --output-name MyBuild.apk \
  --source-description "Tekken 1.5, versionCode 498080, sha256 84f1a8e1..."
```

The patch stores only what is not already in the original APK; `kazan_patch.py` rebuilds your APK
byte for byte (including your signature). Publish the `.kzp`, never the APK or your key.

## Repository map

| Path | What |
|---|---|
| `client/online/` | `TekkenOnline.dll` source and its Cecil hook scripts |
| `client/patchers/` | dnlib IL patchers (Cloud.On, Dojo list, co-op) |
| `client/smali-networkplugin/` | WebSocket VS plugin (smali) |
| `content/custom/` | Summer Eliza content pipeline |
| `port64/unity/` | Unity 2017.4.40 project used for the IL2CPP export |
| `port64/scripts/` | 64-bit pipeline: export, data conversion, APK assembly, CRI shim, memory fix, analysis helpers |
| `port64/bcrecomp/` | static recompiler for the 32-bit fight engine |
| `port64/armhost/` | ARM32 emulator host used by the CRI shim (plus the older full-emulation experiment) |
| `patcher/` | `.kzp` format: maker and applier |
| `server/` | the online server |

Not included on purpose: decompiled game code, game assets, and machine-generated translations of
the game's libraries (`port64/bcrecomp/gen/`, `cri_hle_gen.c`). Generate them locally from your own
copy of the game with the steps above.
