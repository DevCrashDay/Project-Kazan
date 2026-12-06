# Builds PatchCoop.exe with csc.exe against dnlib.dll
param(
    [string]$OutDir = (Join-Path (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path "client\build\patch")
)
$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$DnlibRef = Join-Path $RepoRoot "toolchain\dnlib\dnlib.dll"

New-Item -ItemType Directory -Force $OutDir | Out-Null
Copy-Item -Force $DnlibRef (Join-Path $OutDir "dnlib.dll")

$OutExe = Join-Path $OutDir "PatchCoop.exe"
$Source = Join-Path $PSScriptRoot "PatchCoop.cs"
$Csc = "C:\Windows\Microsoft.NET\Framework\v4.0.30319\csc.exe"

& $Csc /nologo /target:exe "/out:$OutExe" "/r:$(Join-Path $OutDir 'dnlib.dll')" $Source
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Output "built $OutExe"
