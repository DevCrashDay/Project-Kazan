# port64 performance plan: builds the managed side of the perf build.
#  1. patch-perf.ps1 on the base Assembly-CSharp.dll (probe wrappers, BattleCoreMain.OnGUI removed)
#  2. TekkenPerf.dll (Probe + generated ProbeNames.cs)
# Output: -OutDir gets Assembly-CSharp.dll and TekkenPerf.dll. Copy both into the Unity project's
# Assets/Plugins/Game (and the managed set) before the IL2CPP export; TekkenOnline.dll (client
# compile.ps1) references TekkenPerf for Perf.cs.
# Usage: build-perf.ps1 [-Base <dir with the unpatched Assembly-CSharp.dll>] [-OutDir <dir>]
param(
  [string]$Base = "$PSScriptRoot\..\..\..\port64\unity\managed-acct",
  [string]$OutDir = "$PSScriptRoot\..\..\..\port64\unity\perf"
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$Managed = "$PSScriptRoot\..\..\..\game\decoded\tekken\assets\bin\Data\Managed"
New-Item -ItemType Directory -Force $OutDir | Out-Null
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here "patch-perf.ps1") `
  -In (Join-Path $Base "Assembly-CSharp.dll") -Out (Join-Path $OutDir "Assembly-CSharp.dll") -Names (Join-Path $here "ProbeNames.cs")
if ($LASTEXITCODE -ne 0) { throw "patch-perf failed" }
& C:\Windows\Microsoft.NET\Framework\v4.0.30319\csc.exe /nologo /target:library /nostdlib /noconfig /optimize+ `
  ("/r:" + (Join-Path $Managed "mscorlib.dll")) ("/r:" + (Join-Path $Managed "System.dll")) `
  ("/out:" + (Join-Path $OutDir "TekkenPerf.dll")) (Join-Path $here "TekkenPerf.cs") (Join-Path $here "ProbeNames.cs")
if ($LASTEXITCODE -ne 0) { throw "csc failed" }
Get-ChildItem $OutDir -Filter *.dll | Select-Object Name, Length
