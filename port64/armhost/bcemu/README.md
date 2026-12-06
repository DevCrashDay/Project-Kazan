# bcemu: run the 32-bit libBattleCore.so inside a 64-bit build

Tekken Mobile's fight engine `libBattleCore.so` exists only as 32-bit ARM code and
there is no source. A 64-bit (arm64-v8a) build of the game ships this shim as
`lib/arm64-v8a/libBattleCore.so` and the untouched original as
`lib/arm64-v8a/libBattleCore_arm32.so`. The shim exports the same functions; each
call runs the original code in an embedded ARM32 CPU emulator (Unicorn, ARM only).

This only replaces libBattleCore. The rest of the game (Unity player, Mono) still
needs its own arm64 build: see the plan doc.

| File | What it is |
|---|---|
| `arm32emu.c/.h` | Loader + emulator: maps the ELF, relocates, links imports to host thunks (libc, math, liblog, C++ new/delete, guards, pthread stubs), runs constructors, calls functions, guest heap, nested calls. |
| `jni_bridge.c/.h` | The guest's JNIEnv/JavaVM, forwarded to the real JVM: classes, method/field IDs, all Call*Method forms, fields, strings, primitive arrays, refs, exceptions, RegisterNatives. |
| `shim_main.c` | Generic shim: finds `libBattleCore_arm32.so` next to itself, loads it on JNI_OnLoad or on the first DllImport call, runs the guest JNI_OnLoad. |
| `gen_shim.py` | Generates `shim_exports.inc` (one forwarder per exported function) from a JSON spec. The spec comes from the inspection report: C# `[DllImport]` signatures and Java `native` methods. |
| `CMakeLists.txt`, `build-android.bat` | NDK build of the arm64 shim, 16 KB page aligned, Unicorn linked in statically (about 2 MB). |
| `build-host.sh`, `test/` | Linux tests: a stand-in ARM32 library built with clang, a C test, a C "DllImport" test, and real-JVM tests. |

## Test results (cloud, Linux x86_64, 2026-11-05)

All pass: constructors, softfp float/double calls, VFP code, malloc/memcpy/snprintf/log
thunks, stack protector, missing-import reporting, Java -> guest `Java_*` export,
`byte[]` round trip, RegisterNatives methods, guest -> real Java calls, and re-entry
(guest -> Java -> guest native -> back).

Speed: a deliberately heavy frame (6,400 object updates with a `sinf` thunk each)
takes about 2.5 ms; a small call costs about 0.08 ms including the shim. A phone CPU
will be slower than the cloud machine, but a 60 fps frame has 16.7 ms.

## Not done yet

- The spec for the real library: needs the inspection report (`arm64\inspect.bat`).
- Thunks only cover common libc/libm. Anything else shows up as
  "guest import without thunk" in logcat at load time; add it to `THUNKS` in `arm32emu.c`.
- Not yet supported: guest threads (`pthread_create`), `pthread_once` on first use,
  callbacks from thunks into the guest (`qsort`, `bsearch`), RELA or Android packed
  relocations, guest TLS. The inspection report shows whether any of these are needed.
- Not built with the NDK yet (no NDK in the cloud); `build-android.bat` is untested.
