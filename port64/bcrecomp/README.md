# `bcrecomp` — Static ARM32-to-C Recompiler for `libBattleCore.so`

`bcrecomp` translates the 32-bit `armeabi-v7a` `libBattleCore.so` (ARM32 + Thumb-2 + VFPv3 + NEON, 402,288 instructions across `.plt`, `.text`, and `libgcc`) into portable 64-bit C and compiles it into native 64-bit shared libraries (`arm64-v8a`, `x86_64`, and `linux-x86_64`) with **zero runtime emulator dependency** and **byte-for-byte / bit-for-bit parity** against the 32-bit binary under Unicorn Cortex-A15.

## Layout

- `ghidra_scripts/ExportCodeMap.java` + `code_map.json` — Ghidra 12.2 headless code/function map.
- `census.py` + `base_mnemonics.json` — Capstone instruction & mnemonic census.
- `pinvoke_sigs.json` — All 163 managed `[DllImport("BattleCore")]` signatures extracted from `BattleCoreCL.dll` and `Assembly-CSharp.dll`.
- `lift.py` — Static lifter (Ghidra runs + recursive descent from `.ARM.exidx`, `R_ARM_RELATIVE` vtables, exports, and `.plt`) emitting 393 chunks across `gen/lifted_00.c`..`gen/lifted_15.c`, `gen/dispatch_table.c`, `gen/elf_image.c`, and `gen/exports_shim.c`.
- `rt/bcrecomp_rt.h`, `rt/bcrecomp_rt.c` — 64-bit runtime: 4 GiB `MAP_NORESERVE` guest arena, self-contained ELF32 loader/relocator, bit-exact Cortex-A15 `vrsqrte.f32` LUT, Bionic ABI tables, real OS `pthread` worker threads/mutexes/condvars/semaphores, and host thunks.
- `rt/test_driver.c` — Native 64-bit lifecycle, simulation, marshaling, and timing harness.
- `build_wsl.sh` / `rebuild_changed.sh` — Full and incremental parallel builds for Linux `x86_64`, Android `arm64-v8a`, and Android `x86_64` (NDK r27c, `-Wl,-z,max-page-size=16384` for 16 KB page support).
- `verify_vs_unicorn.py` — Differential verification harness comparing 32-bit Unicorn (`port64/re/arm32lab/armrun.py`) against native 64-bit `bcrecomp`.

## Commands

```powershell
# 1. Regenerate lifted C sources in port64/bcrecomp/gen/
python port64/bcrecomp/lift.py

# 2. Full parallel build (Linux x86_64 + Android arm64-v8a + Android x86_64)
wsl -- bash port64/bcrecomp/build_wsl.sh

# 3. Differential byte-for-byte verification against 32-bit Unicorn
python port64/bcrecomp/verify_vs_unicorn.py
```
