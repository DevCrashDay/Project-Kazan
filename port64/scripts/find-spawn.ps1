$ErrorActionPreference = "Stop"
$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir "Assembly-CSharp.dll")))
foreach ($t in $mod.GetTypes()) { if ($t.Name -notlike '*Start*AnonStorey0*') { continue }
  foreach ($m in $t.Methods) { if (-not $m.HasBody) { continue }
    foreach ($ins in $m.Body.Instructions) { $o = ""; try { $o = $ins.Operand.FullName } catch {}
      if ($o -like '*UnityExtension::SpawnPrefab*') { "{0} :: {1}  -> {2}" -f $t.FullName, $m.Name, $o } } } }
