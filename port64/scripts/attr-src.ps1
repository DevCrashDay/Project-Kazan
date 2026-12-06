$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
foreach ($n in "BattleCoreCL","Assembly-CSharp") {
 $mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir ($n + ".dll"))))
 Write-Host ("== " + $n + " refs: " + (($mod.GetAssemblyRefs() | % { $_.Name }) -join ', '))
 foreach ($tr in $mod.GetTypeRefs()) { if ($tr.Name -like '*PInvokeCallback*') { Write-Host ("  typeref " + $tr.FullName + " scope " + $tr.ResolutionScope) } }
 foreach ($t in $mod.GetTypes()) { if ($t.Name -like '*PInvokeCallback*') { Write-Host ("  typedef " + $t.FullName) } }
}
