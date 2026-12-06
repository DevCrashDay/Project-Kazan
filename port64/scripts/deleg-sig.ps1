$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes("$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed\BattleCoreCL.dll"))
foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) { if ($m.Name -like 'SetDelegate_*' -and $m.IsPinvokeImpl) {
  $p = $m.Parameters | Where-Object { $_.IsNormalMethodParameter } | Select-Object -First 1
  $dt = $p.Type.TypeDefOrRef; if ($dt -isnot [dnlib.DotNet.TypeDef]) { $dt = $dt.ResolveTypeDef() }; $inv = $dt.FindMethod("Invoke")
  "{0} -> {1}" -f $m.Name, $inv.FullName } } }
