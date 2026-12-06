# Read-only: list every P/Invoke that takes a delegate, every call site, and the ldftn target
# feeding it, with static / [MonoPInvokeCallback] status (what IL2CPP requires).
$ErrorActionPreference = "Stop"
$Dir = "$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$names = "Assembly-CSharp","Assembly-CSharp-firstpass","BattleCoreCL","TekkenOffline","TekkenOnline","Firebase.App","Firebase.Auth","Firebase.Database","Firebase.Platform","Facebook.Unity","Facebook.Unity.Android","UnityEngine.Purchasing","Stores","Security"
function IsDelegate($ts) {
  try { $td = $ts.ToTypeDefOrRef().ResolveTypeDef() } catch { return $false }
  if ($td -eq $null) { return $false }
  return ($td.BaseType -ne $null -and $td.BaseType.FullName -eq 'System.MulticastDelegate')
}
$pinv = @{}
$mods = @()
foreach ($n in $names) {
  $p = Join-Path $Dir ($n + ".dll"); if (-not (Test-Path $p)) { continue }
  $ctx = [dnlib.DotNet.ModuleDef]::CreateModuleContext()
  $asmRes = $ctx.AssemblyResolver; $asmRes.PreSearchPaths.Add($Dir)
  $mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($p), $ctx)
  $mods += $mod
  foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) {
    if ($m.ImplMap -eq $null) { continue }
    $dp = @(); foreach ($pa in $m.MethodSig.Params) { if (IsDelegate $pa) { $dp += $pa.FullName } }
    if ($dp.Count -gt 0) { $pinv[$m.FullName] = 1; Write-Host ("PINVOKE " + $n + " " + $m.ImplMap.Module.Name + "!" + $m.ImplMap.Name + "  delegates: " + ($dp -join ", ")) }
  } }
}
Write-Host "=== call sites ==="
foreach ($mod in $mods) { foreach ($t in $mod.GetTypes()) { foreach ($m in $t.Methods) {
  if (-not $m.HasBody) { continue }
  $ins = $m.Body.Instructions
  for ($i = 0; $i -lt $ins.Count; $i++) {
    if ($ins[$i].OpCode.Code.ToString() -notin 'Call','Callvirt') { continue }
    $d = ""; try { $d = $ins[$i].Operand.FullName } catch {}
    if (-not $pinv.ContainsKey($d)) { continue }
    $tgt = "?"
    for ($j = $i - 1; $j -ge [Math]::Max(0, $i - 12); $j--) {
      $c = $ins[$j].OpCode.Code.ToString()
      if ($c -eq 'Ldftn' -or $c -eq 'Ldvirtftn') { $tm = $ins[$j].Operand; $r = $null; try { $r = $tm.ResolveMethodDef() } catch {}
        $st = if ($r) { $r.IsStatic } else { '?' }
        $attr = if ($r) { [bool]($r.CustomAttributes | Where-Object { $_.TypeFullName -like '*MonoPInvokeCallback*' }) } else { '?' }
        $tgt = ("ldftn " + $tm.FullName + " static=" + $st + " MonoPInvokeCallback=" + $attr); break }
      if ($c -eq 'Ldsfld' -or $c -eq 'Ldfld') { $tgt = ("field " + $ins[$j].Operand.FullName); break }
    }
    Write-Host ("  " + $t.FullName + "::" + $m.Name + " -> " + ($d -replace '^.*::','') + " | " + $tgt)
  }
} } }
