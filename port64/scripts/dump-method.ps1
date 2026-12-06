param([string]$Asm,[string]$TypeLike,[string]$MethodLike)
$ErrorActionPreference = "Stop"
$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir ($Asm + ".dll"))))
foreach ($t in $mod.GetTypes()) { if ($t.FullName -notlike $TypeLike) { continue }
  foreach ($m in $t.Methods) { if ($m.Name -notlike $MethodLike) { continue }
    "== {0}::{1}  pinvoke={2} {3}" -f $t.FullName, $m.FullName, $m.IsPinvokeImpl, $(if ($m.ImplMap) { "$($m.ImplMap.Module.Name)!$($m.ImplMap.Name)" } else { "" })
    if ($m.HasBody) { foreach ($ins in $m.Body.Instructions) { "  " + $ins.ToString() } } } }
