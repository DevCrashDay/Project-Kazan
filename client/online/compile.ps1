# Compiles Online.cs into TekkenOnline.dll against the game's own Managed DLLs.
# Usage: powershell -ExecutionPolicy Bypass -File compile.ps1 [-Out <path>] [-Managed <dir>]
# C# 5 only (.NET Framework csc): no $"", no ?., no expression-bodied members, no nameof.
param(
    [string]$Out = (Join-Path $PSScriptRoot "..\build\TekkenOnline.dll"),
    [string]$Managed = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed",
    # port64 perf build (Perf.cs): from apktool port64/scripts/perf/build-perf.ps1
    [string]$TekkenPerf = "$PSScriptRoot\..\..\port64\unity\perf\TekkenPerf.dll"
)
$ErrorActionPreference = "Stop"
$names = "mscorlib", "System", "System.Core", "UnityEngine", "UnityEngine.CoreModule",
         "UnityEngine.IMGUIModule", "UnityEngine.UI", "UnityEngine.TextRenderingModule", "UnityEngine.UIModule", "TekkenOffline",
         "Assembly-CSharp", "BattleCoreCL"
$refs = @(foreach ($n in $names) { "/r:" + (Join-Path $Managed "$n.dll") })
$refs += "/r:" + $TekkenPerf
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
& C:\Windows\Microsoft.NET\Framework\v4.0.30319\csc.exe /nologo /target:library /nostdlib /noconfig `
    $refs "/out:$Out" (Get-ChildItem $PSScriptRoot -Filter *.cs | Where-Object { $_.Name -ne "Cloud.On.cs" } | ForEach-Object { $_.FullName })
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Output "built $Out"
