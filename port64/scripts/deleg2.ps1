$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes("$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed\BattleCoreCL.dll"))
foreach ($t in $mod.GetTypes()) { if ($t.Name -like '*RequestEvent*') { $inv = $t.FindMethod("Invoke"); if ($inv) { $inv.FullName; foreach ($p in $inv.Parameters) { if ($p.ParamDef -and $p.ParamDef.MarshalType) { "  " + $p.Name + " " + $p.ParamDef.MarshalType } } } } }
