$ErrorActionPreference = "Stop"
$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
foreach ($n in $args) {
  $mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir ($n + ".dll"))))
  foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) {
    if ($m.ImplMap -ne $null -and ($m.ImplMap.Name -like '*Set_*' -or $m.ImplMap.Name -like '*allback*' -or $m.ImplMap.Name -like '*Func*' -or $m.ImplMap.Name -like '*Handler*')) {
      Write-Host ("PINV " + $n + " " + $m.ImplMap.Module.Name + "!" + $m.ImplMap.Name + " (" + (($m.MethodSig.Params | % { $_.FullName }) -join ", ") + ")") }
    if (-not $m.HasBody) { continue }
    foreach ($ins in $m.Body.Instructions) { $d = ""; try { $d = $ins.Operand.FullName } catch {}
      if ($d -like '*GetFunctionPointerForDelegate*') { Write-Host ("GFPD " + $n + " " + $t.FullName + "::" + $m.Name) } }
    foreach ($ca in $m.CustomAttributes) { if ($ca.TypeFullName -like '*PInvokeCallback*') { Write-Host ("ATTR " + $n + " " + $t.FullName + "::" + $m.Name + " static=" + $m.IsStatic) } }
  } }
}
