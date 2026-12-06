$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
[void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib))
foreach ($n in "Assembly-CSharp","Assembly-CSharp-firstpass","TekkenOffline","TekkenOnline") {
 $mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir ($n + ".dll"))))
 foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) { if (-not $m.HasBody) { continue }
  $ins = $m.Body.Instructions
  for ($i = 0; $i -lt $ins.Count; $i++) { $d = ""; try { $d = $ins[$i].Operand.FullName } catch {}
   if ($d -match 'System.Reflection.Assembly::(Load|LoadFrom|LoadFile)\(' -or $d -match 'System.AppDomain::(Load|add_AssemblyResolve)' -or $d -match 'Activator::CreateInstance' -or $d -match 'Assembly::GetType\(') {
     $ctx = @(); for ($j = [Math]::Max(0,$i-4); $j -lt $i; $j++) { if ($ins[$j].OpCode.Code.ToString() -eq 'Ldstr') { $ctx += $ins[$j].Operand } }
     Write-Host ($n + " | " + $t.FullName + "::" + $m.Name + " | " + ($d -replace '^\S+ ','') + " | " + ($ctx -join ' ')) } } } }
}
