$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes("$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed\Assembly-CSharp-firstpass.dll"))
foreach ($t in $mod.GetTypes()) {
  if (($t.IsEnum -and $t.Name -eq 'Status' -and $t.FullName -like 'Cri*') -or $t.FullName -like '*EstimatorInfo*') {
    $s = ($t.Fields | Where-Object { -not $_.IsSpecialName } | % { if ($t.IsEnum) { "$($_.Name)=$($_.Constant.Value)" } else { "$($_.FieldType.FullName) $($_.Name)" } }) -join ", "
    "{0}: {1}" -f $t.FullName, $s }
  foreach ($m in $t.Methods) { if (-not $m.HasBody) { continue }
    $ins = $m.Body.Instructions
    for ($i = 0; $i -lt $ins.Count; $i++) { $o = ""; try { $o = $ins[$i].Operand.FullName } catch {}
      if ($o -like '*criWareUnity_GetVersionNumber*') {
        $ctx = ($ins[[Math]::Max(0,$i-3)..[Math]::Min($ins.Count-1,$i+6)] | % { $_.ToString() }) -join " | "
        "VER {0}::{1}: {2}" -f $t.FullName, $m.Name, $ctx } } } }
