# IL2CPP fix: BattleCoreExtInterfaceCSharp hands 16 delegates to INSTANCE methods to native code.
# IL2CPP only marshals delegates to static methods marked [MonoPInvokeCallback]. This adds a static
# s_inst field, 16 static trampolines S_<name> that forward to s_inst.<name>, and rewires the ctor.
param([string]$In, [string]$Out)
$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($In))
$cor = $mod.CorLibTypes
$OC = [dnlib.DotNet.Emit.OpCodes]

# --- attribute type AOT.MonoPInvokeCallbackAttribute(Type) ---
$attrBaseRef = New-Object dnlib.DotNet.TypeRefUser($mod, "System", "Attribute", $cor.AssemblyRef)
$typeRef = New-Object dnlib.DotNet.TypeRefUser($mod, "System", "Type", $cor.AssemblyRef)
$attr = New-Object dnlib.DotNet.TypeDefUser("AOT", "MonoPInvokeCallbackAttribute", $attrBaseRef)
$attr.Attributes = [dnlib.DotNet.TypeAttributes]"Public, Sealed, BeforeFieldInit"
$mod.Types.Add($attr)
$typeSig = New-Object dnlib.DotNet.ClassSig($typeRef)
$ctorSig = [dnlib.DotNet.MethodSig]::CreateInstance($cor.Void, [dnlib.DotNet.TypeSig[]]@($typeSig))
$actor = New-Object dnlib.DotNet.MethodDefUser(".ctor", $ctorSig, [dnlib.DotNet.MethodImplAttributes]::IL, [dnlib.DotNet.MethodAttributes]"Public, HideBySig, SpecialName, RTSpecialName")
$baseCtor = New-Object dnlib.DotNet.MemberRefUser($mod, ".ctor", [dnlib.DotNet.MethodSig]::CreateInstance($cor.Void), $attrBaseRef)
$actor.Body = New-Object dnlib.DotNet.Emit.CilBody
$actor.Body.Instructions.Add($OC::Ldarg_0.ToInstruction())
$actor.Body.Instructions.Add($OC::Call.ToInstruction([dnlib.DotNet.IMethod]$baseCtor))
$actor.Body.Instructions.Add($OC::Ret.ToInstruction())
$attr.Methods.Add($actor)

$t = $mod.Find("BandaiNamco.BattleCore.BattleCoreExtInterfaceCSharp", $false)
$inst = New-Object dnlib.DotNet.FieldDefUser("s_inst", (New-Object dnlib.DotNet.FieldSig((New-Object dnlib.DotNet.ClassSig($t)))), [dnlib.DotNet.FieldAttributes]"Public, Static")
$t.Fields.Add($inst)
$ctor = $t.FindMethod(".ctor")
$ins = $ctor.Body.Instructions
# store this right after the base Object::.ctor call
$bi = -1; for ($i = 0; $i -lt $ins.Count; $i++) { if ($ins[$i].OpCode.Code.ToString() -eq 'Call' -and $ins[$i].Operand.Name -eq '.ctor') { $bi = $i; break } }
if ($bi -lt 0) { throw "base ctor call not found" }
$ins.Insert($bi + 1, $OC::Ldarg_0.ToInstruction())
$ins.Insert($bi + 2, $OC::Stsfld.ToInstruction([dnlib.DotNet.IField]$inst))

$n = 0
for ($i = 0; $i -lt $ins.Count; $i++) {
  $code = $ins[$i].OpCode.Code.ToString()
  if ($code -ne 'Ldftn' -and $code -ne 'Ldvirtftn') { continue }
  $m = $ins[$i].Operand
  if ($m.DeclaringType.FullName -ne $t.FullName -or $m.IsStatic) { continue }
  if ($code -eq 'Ldftn') { if ($ins[$i-1].OpCode.Code.ToString() -ne 'Ldarg_0') { throw ("unexpected receiver before ldftn " + $m.Name) }; $recv = $ins[$i-1]; $dupI = $null }
  else { if ($ins[$i-1].OpCode.Code.ToString() -ne 'Dup' -or $ins[$i-2].OpCode.Code.ToString() -ne 'Ldarg_0') { throw ("unexpected receiver before ldvirtftn " + $m.Name) }; $recv = $ins[$i-2]; $dupI = $ins[$i-1] }
  $dctor = $null; for ($j = $i + 1; $j -lt $i + 4; $j++) { if ($ins[$j].OpCode.Code.ToString() -eq 'Newobj') { $dctor = $ins[$j].Operand; break } }
  if ($dctor -eq $null) { throw ("no delegate newobj after ldftn " + $m.Name) }
  $ps = [dnlib.DotNet.TypeSig[]]@($m.MethodSig.Params)
  $ssig = [dnlib.DotNet.MethodSig]::CreateStatic($m.MethodSig.RetType, $ps)
  $s = New-Object dnlib.DotNet.MethodDefUser(("S_" + $m.Name), $ssig, [dnlib.DotNet.MethodImplAttributes]::IL, [dnlib.DotNet.MethodAttributes]"Public, Static, HideBySig")
  # copy parameter names (marshalling attrs like [MarshalAs] on params)
  foreach ($pd in $m.ParamDefs) { $np = New-Object dnlib.DotNet.ParamDefUser($pd.Name, $pd.Sequence, $pd.Attributes); if ($pd.MarshalType) { $np.MarshalType = $pd.MarshalType }; $s.ParamDefs.Add($np) }
  $s.Body = New-Object dnlib.DotNet.Emit.CilBody
  $b = $s.Body.Instructions
  $b.Add($OC::Ldsfld.ToInstruction([dnlib.DotNet.IField]$inst))
  for ($k = 0; $k -lt $ps.Count; $k++) { $b.Add($OC::Ldarg.ToInstruction($s.Parameters[$k])) }
  $b.Add($OC::Callvirt.ToInstruction([dnlib.DotNet.IMethod]$m))
  $b.Add($OC::Ret.ToInstruction())
  $s.Body.SimplifyMacros($s.Parameters); $s.Body.OptimizeMacros()
  $ca = New-Object dnlib.DotNet.CustomAttribute([dnlib.DotNet.ICustomAttributeType]$actor)
  $ca.ConstructorArguments.Add((New-Object dnlib.DotNet.CAArgument($typeSig, (New-Object dnlib.DotNet.ClassSig($dctor.DeclaringType)))))
  $s.CustomAttributes.Add($ca)
  $t.Methods.Add($s)
  $recv.OpCode = $OC::Ldnull; $recv.Operand = $null
  if ($dupI) { $dupI.OpCode = $OC::Nop }
  $ins[$i].OpCode = $OC::Ldftn; $ins[$i].Operand = $s
  $n++
  Write-Host ("  trampoline S_" + $m.Name + "  [" + $dctor.DeclaringType.Name + "]")
}
if ($n -ne 16) { throw ("expected 16 callbacks, patched " + $n) }
$ctor.Body.SimplifyBranches(); $ctor.Body.OptimizeBranches()
$mod.Write($Out)
# reload and assert
$chk = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($Out))
$ct = $chk.Find("BandaiNamco.BattleCore.BattleCoreExtInterfaceCSharp", $false)
$cnt = @($ct.Methods | ? { $_.Name -like 'S_*' -and $_.IsStatic -and $_.CustomAttributes.Count -eq 1 }).Count
$bad = 0; foreach ($x in $ct.FindMethod(".ctor").Body.Instructions) { $xc = $x.OpCode.Code.ToString(); if (($xc -eq 'Ldftn' -or $xc -eq 'Ldvirtftn') -and -not $x.Operand.IsStatic) { $bad++ } }
Write-Host ("patched=" + $n + " reloaded static trampolines=" + $cnt + " instance ldftn left=" + $bad)
if ($cnt -ne 16 -or $bad -ne 0) { throw "verification failed" }
