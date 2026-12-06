$ErrorActionPreference = "Stop"
$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
foreach ($n in "BattleCoreCL","Assembly-CSharp","Assembly-CSharp-firstpass") {
  $mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes((Join-Path $Dir ($n + ".dll"))))
  foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) {
    if (-not $m.HasBody) { continue }
    $ins = $m.Body.Instructions
    for ($i = 0; $i -lt $ins.Count; $i++) {
      $c = $ins[$i].OpCode.Code.ToString()
      if ($c -ne 'Ldftn' -and $c -ne 'Ldvirtftn') { continue }
      $tm = $ins[$i].Operand
      # what delegate is constructed and where does it go
      $ctor = ""; $dest = ""
      for ($j = $i + 1; $j -le [Math]::Min($i + 6, $ins.Count - 1); $j++) { $d = ""; try { $d = $ins[$j].Operand.FullName } catch {}
        if ($ins[$j].OpCode.Code.ToString() -eq 'Newobj') { $ctor = $d }
        elseif ($ctor -ne "" -and $d -ne "") { $dest = $d; break } }
      if ($ctor -notlike '*BattleCore*' -and $dest -notlike '*BattleCore*' -and $ctor -notlike '*Cri*' -and $dest -notlike '*Cri*') { continue }
      $r = $null; try { $r = $tm.ResolveMethodDef() } catch {}
      $st = if ($r) { $r.IsStatic } else { '?' }
      $attr = if ($r) { [bool]($r.CustomAttributes | ? { $_.TypeFullName -like '*MonoPInvokeCallback*' }) } else { '?' }
      Write-Host ($n + " | " + $t.FullName + "::" + $m.Name + " | target " + $tm.FullName + " static=" + $st + " attr=" + $attr + " | ctor " + ($ctor -replace '^.*? ','') + " | -> " + ($dest -replace '^.*? ',''))
    }
  } }
}
