$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
[void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib))
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes("$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed\BattleCoreCL.dll"))
$t = $mod.Find("BandaiNamco.BattleCore.BattleCoreExtInterfaceCSharp", $false)
$c = $t.FindMethod(".ctor"); $ins = $c.Body.Instructions
for ($i = 0; $i -lt 14; $i++) { $x = $ins[$i]; Write-Host ($i.ToString() + " " + $x.OpCode.Code + " | " + $x.Operand + " | optype=" + $(if($x.Operand){$x.Operand.GetType().Name}) ) }
$m = ($ins | ? { $_.OpCode.Code.ToString() -eq 'Ldftn' } | select -First 1).Operand
Write-Host ("decl=" + $m.DeclaringType.FullName + " t=" + $t.FullName + " static=" + $m.IsStatic)
