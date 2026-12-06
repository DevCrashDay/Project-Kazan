$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes("$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed\BattleCoreCL.dll"))
foreach ($t in $mod.GetTypes()) {
  if (-not $t.IsValueType -or $t.IsEnum) { continue }
  $fs = $t.Fields | Where-Object { -not $_.IsStatic }
  $s = ($fs | % { $mt = ""; if ($_.MarshalType) { $mt = "[" + $_.MarshalType.ToString() + "]" }; "$($_.FieldType.FullName) $($_.Name)$mt" }) -join "; "
  "{0} (pack={1} size={2}): {3}" -f $t.FullName, $t.PackingSize, $t.ClassSize, $s }
