$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir "BattleCoreCL.dll")))
foreach ($t in $mod.GetTypes()) { if ($t.FullName -notlike '*BattleCoreExtInterface*') { continue }
  Write-Host ("TYPE " + $t.FullName + " sealed=" + $t.IsSealed)
  foreach ($f in $t.Fields) { Write-Host ("   F " + $(if($f.IsStatic){'static '}else{''}) + $f.FieldType.FullName + " " + $f.Name) }
  foreach ($m in $t.Methods) { Write-Host ("   M " + $(if($m.IsStatic){'static '}else{''}) + $m.FullName + " attrs=" + (($m.CustomAttributes | % { $_.TypeFullName }) -join ',')) }
}
$t = $mod.Find("BandaiNamco.BattleCore.BattleCoreExtInterfaceCSharp", $false)
$m = $t.FindMethod(".ctor"); Write-Host "=== ctor IL ==="; foreach ($i in $m.Body.Instructions) { Write-Host ("   " + $i) }
