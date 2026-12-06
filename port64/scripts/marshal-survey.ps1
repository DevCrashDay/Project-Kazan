$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
foreach ($n in "Assembly-CSharp","BattleCoreCL") {
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes("$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed\$n.dll"))
foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) { if (-not $m.HasBody) { continue }
  $hits = @()
  $ins = $m.Body.Instructions
  for ($i=0; $i -lt $ins.Count; $i++) { $o = ""; try { $o = $ins[$i].Operand.FullName } catch {}
    if ($o -like '*Marshal::Read*' -or $o -like '*Marshal::PtrToStructure*' -or $o -like '*Marshal::PtrToString*' -or $o -like '*Marshal::Copy*' -or $o -like '*Marshal::SizeOf*') {
      $prev = if ($i -gt 0) { $ins[$i-1].ToString() } else { "" }
      $hits += ($o -replace '^.*Marshal::','') + "   <- " + $prev } }
  if ($hits.Count -gt 0 -and ($t.FullName -like '*BattleCore*' -or $t.FullName -like '*BNSFight*' -or $t.FullName -like '*BCInterface*')) {
    "== $n $($t.FullName)::$($m.Name)"; $hits | % { "   $_" } } } } }
