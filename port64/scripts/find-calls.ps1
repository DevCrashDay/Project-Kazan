param([string]$Pattern)
$ErrorActionPreference = "Stop"
$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
foreach ($n in "Assembly-CSharp","Assembly-CSharp-firstpass","BattleCoreCL") {
  $mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir ($n + ".dll"))))
  foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) { if (-not $m.HasBody) { continue }
    foreach ($ins in $m.Body.Instructions) { $o = ""; try { $o = $ins.Operand.FullName } catch {}
      if ($o -like $Pattern) { "{0}: {1}::{2} -> {3}" -f $n, $t.FullName, $m.Name, $o } } } } }
