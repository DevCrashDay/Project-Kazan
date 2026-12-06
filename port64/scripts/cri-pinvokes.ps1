$ErrorActionPreference = "Stop"
$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$seen = @{}
foreach ($f in Get-ChildItem $Dir -Filter *.dll) {
  try { $mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($f.FullName)) } catch { continue }
  foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) {
    if ($m.ImplMap -eq $null) { continue }
    $lib = $m.ImplMap.Module.Name
    if ($lib -notlike '*cri*') { continue }
    $name = $m.ImplMap.Name; if ($seen.ContainsKey($name)) { continue }; $seen[$name] = 1
    $ps = ($m.Parameters | Where-Object { $_.IsNormalMethodParameter } | % { $_.Type.FullName }) -join ";"
    "{0}`t{1}`t{2}`t{3}`t{4}" -f $lib, $name, $m.ReturnType.FullName, $ps, $t.FullName } } }
