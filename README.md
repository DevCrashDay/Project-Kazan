# Project Kazan

A community revival of **Tekken Mobile** (Android). The original servers are gone; Project Kazan
brings the game back with an offline server built into the app plus a shared online server:
accounts with cloud saves, Dojo fights against real players, ranked online VS, leaderboards,
seasons, news and live events.

The game itself is not hosted here. You supply your own copy of the original APK, and the
patcher turns it into the Project Kazan build.

## Install the game

### What you need

- The original Tekken Mobile APK, version **1.5** (versionCode 498080):
  - package `eu.bandainamcoent.tekkenmobile`
  - sha256 `84f1a8e1f077a44ca400ff2273ec5290aa116078331b94647e65e065a3b5daf7`
  - size 952,353,205 bytes
- Python 3.8 or newer ([python.org](https://www.python.org/downloads/)). No extra packages.
- From the [latest release](../../releases/latest): `ProjectKazan-<version>.kzp` and
  `ProjectKazan-<version>-patcher.zip`.

### Patch

Unzip the patcher, and put the `.kzp` file and your original APK in the same folder.

**Windows:** double-click `patch.bat` (or drag the original APK onto it).

**Linux / macOS / Windows command line:**

```
python3 kazan_patch.py <original.apk> ProjectKazan-1.0.kzp
```

The patcher checks every game file it takes from your APK and the sha256 of the result, so it
either produces exactly the release build or stops with an error. It takes about a minute and
needs ~1.5 GB of free disk space. Output: `ProjectKazan-1.0.apk`.

### Install on the phone

- The build contains 64-bit (arm64-v8a) and 32-bit (armeabi-v7a) code, so it also runs on
  64-bit-only phones.
- If the original Play Store version is installed, uninstall it first (different signature).
- Earlier Project Kazan builds update in place and keep the save.
- Install with `adb install -r ProjectKazan-1.0.apk`, or copy the APK to the phone and open it.

### Choosing a server

The game connects to the community server by default. To play on another server:

1. Start the game. A **Server** button shows on the left of the main menu for the first minute
   (and stays while the server can't be reached).
2. Enter the server address (`http://...` or `https://...`), tap **Test**, then **Save**.
   **Reset** returns to the built-in server.

The address is stored in
`Android/data/eu.bandainamcoent.tekkenmobile/files/tekkenoffline/server.txt`
(one line), so it can also be set with `adb push`.

Story mode, the store and the inventory keep working offline when no server is reachable.

## Run your own server

The server is in [`server/`](server/): a single Python program (`server.py`) with SQLite, no
dependencies beyond Python 3.10+. It serves accounts and cloud saves, Dojo matchmaking, ranked
VS over WebSocket, leaderboards, seasons, the Dojo Cup, news/update notices, data patches and
an admin panel.

- **Windows quick start:** [`server/README.md`](server/README.md)
- **Linux (systemd) operations guide:** [`server/deploy/linux/README.md`](server/deploy/linux/README.md)

Tests: `cd server && python -m unittest discover -p "test_*.py"`.

## Repository layout

| Path | What |
|---|---|
| `patcher/kazan_patch.py` | applies a `.kzp` patch to the original APK (standard library only) |
| `patcher/patch.bat` | Windows wrapper for the patcher |
| `patcher/make_patch.py` | maintainers: builds a `.kzp` from the original and a release APK |
| `server/` | the online server, its tests and deployment scripts |
| `client/` | online client (`TekkenOnline.dll`), IL patchers, VS network plugin |
| `port64/` | 64-bit (IL2CPP) port: Unity project, build pipeline, engine recompiler, CRI emulator shim |
| `content/` | custom content pipeline (Summer Eliza) |

How the release APK is built from the original, and how to make your own `.kzp`:
[`BUILDING.md`](BUILDING.md).

### Patch format (`.kzp`)

`KZP1` magic, a little-endian u32 header length, a JSON header, then one LZMA stream. The header
lists operations that rebuild the release APK in order: `["E", entry, sha256, size]` copies the
compressed bytes of an entry from the original APK, `["L", size]` takes the next `size` bytes
from the LZMA stream. The header also holds the expected size and sha256 of the result.

## Disclaimer

Fan project, not affiliated with or endorsed by Bandai Namco. Tekken is a trademark of Bandai
Namco Entertainment Inc. No original game files are distributed in this repository; you need
your own copy of the game.
