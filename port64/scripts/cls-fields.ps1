param([string]$Asm,[string]$TypeLike)
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes("$PSScriptRoot\..\..\game\decoded\tekken\assets\bin\Data\Managed\$Asm.dll"))
foreach ($t in $mod.GetTypes()) { if ($t.FullName -like $TypeLike) {
  "{0}: {1}" -f $t.FullName, (($t.Fields | ? { -not $_.IsStatic } | % { $mt=""; if ($_.MarshalType) { $mt="["+$_.MarshalType+"]" }; "$($_.FieldType.FullName) $($_.Name)$mt" }) -join "; ") } }
