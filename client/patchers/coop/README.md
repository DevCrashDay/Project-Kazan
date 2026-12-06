# Co-op IL Hooks (PatchCoop)

IL patch tool for injecting co-op hooks into `Assembly-CSharp.dll` using dnlib.

## What each hook does

- **H1 (`Bandai.GameSystem.UI.MapView.OnFiltersCreated`)**:
  Before every `ret`, calls `Coop.OnFiltersCreated(this)`. Clones the Local VS tile to create the **CO-OP** menu tile ("CO-OP", "Team up with a friend against a CPU team", "1 fighter each", level 5 lock), wired to open `CoopPanel.OpenLobby()`.
- **H2 (`BandaiNamco.BNSFight.BCInterfaceUnity.GetPlayerInput`)**:
  Method prologue checks `Coop.Active`. When active, routes slot input via `Coop.GetInput(slot)` instead of local `InputManager`.
- **H3 (`BandaiNamco.BNSFight.BattleCoreMain.updateBattleCore`)**:
  Replaces `UnityEngine.Time.deltaTime` with `Coop.FrameDelta()` (lockstep delta) and replaces calls to `Engine.Tick(float, bool)` with `Coop.Tick(float, bool)` so engine ticks only on confirmed frames.
- **H4 (`UnityAIRuntime.Update`)**:
  Prologue checks `Coop.SkipAI()`. When co-op is active on the non-host phone, skips local AI update so slot 1 CPU input is driven solely by the host relay stream.
- **H5 (`BandaiNamco.Common.BindingService.SetResults`)**:
  Prologue calls `Coop.OnResults(results)`. When returning true (co-op run segment end), suppresses the standard results UI and match publication so co-op can transition cleanly between segments.

## Build and Run

1. Build `TekkenOnline.dll`:
   ```powershell
   powershell -ExecutionPolicy Bypass -File client/online/compile.ps1 -Out client/build/patch/TekkenOnline.dll
   ```

2. Build `PatchCoop.exe`:
   ```powershell
   powershell -ExecutionPolicy Bypass -File client/patchers/coop/build.ps1
   ```

3. Patch `Assembly-CSharp.dll`:
   ```powershell
   build/patch/PatchCoop.exe <in Assembly-CSharp.dll> build/patch/TekkenOnline.dll build/patch/Assembly-CSharp.dll
   ```

**Important**: The input must be the game's current `Assembly-CSharp.dll` (which already carries the Dojo list patch). The output replaces `Assembly-CSharp.dll` in the APK build directory (`game/decoded/tekken/assets/bin/Data/Managed/Assembly-CSharp.dll`). That copy step is performed by Claude during the APK build process.
