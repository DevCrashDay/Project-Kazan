# port64: engine->C# event payloads live in the recompiled engine's 32-bit guest memory, so pointer
# fields are 4 bytes and are guest addresses (arena offsets). A few C# handlers decode them with
# Marshal.ReadIntPtr (8 bytes on arm64) -> garbage pointers -> SIGSEGV in String::New.
#  1. BattleCoreCL: adds BandaiNamco.BattleCore.Port64Guest with
#       static extern IntPtr bcr_port64_arena_base()            (DllImport "BattleCore", libBattleCore export)
#       static IntPtr ReadPtr(IntPtr p) { int v = Marshal.ReadInt32(p); return v == 0 ? IntPtr.Zero : new IntPtr(base + (ulong)(uint)v); }
#  2. Assembly-CSharp: every `call Marshal::ReadIntPtr(IntPtr)` in the methods listed in $Sites -> Port64Guest::ReadPtr
#     (sites found by marshal-survey.ps1; all other payload decoders use ReadInt32/PtrToStructure of pointer-free structs).
param([string]$BcIn, [string]$BcOut, [string]$AcIn, [string]$AcOut)
$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$OC = [dnlib.DotNet.Emit.OpCodes]
$Sites = @(
  "BandaiNamco.BNSFight.BCInterfaceUnity::<registerSystemEvent>m__C",
  "BandaiNamco.BNSFight.BCInterfaceUnity::<registerSystemEvent>m__D",
  "BandaiNamco.BNSFight.BattleCoreMain::<SetupDelegates>m__1C")

# ---------- 1. BattleCoreCL ----------
$bc = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($BcIn))
if ($bc.Find("BandaiNamco.BattleCore.Port64Guest", $false)) { throw "BattleCoreCL already has Port64Guest" }
$cor = $bc.CorLibTypes
$objRef = New-Object dnlib.DotNet.TypeRefUser($bc, "System", "Object", $cor.AssemblyRef)
$marshalRef = New-Object dnlib.DotNet.TypeRefUser($bc, "System.Runtime.InteropServices", "Marshal", $cor.AssemblyRef)
$intPtrRef = $cor.IntPtr.TypeDefOrRef
$t = New-Object dnlib.DotNet.TypeDefUser("BandaiNamco.BattleCore", "Port64Guest", $objRef)
$t.Attributes = [dnlib.DotNet.TypeAttributes]"Public, Abstract, Sealed, BeforeFieldInit"
$bc.Types.Add($t)

# DllImport: reuse the module ref of an existing BattleCore P/Invoke
$modRef = $null
foreach ($ty in $bc.GetTypes()) { foreach ($m in $ty.Methods) { if ($m.ImplMap -and $m.ImplMap.Module.Name -eq "BattleCore") { $modRef = $m.ImplMap.Module; break } }; if ($modRef) { break } }
if (-not $modRef) { throw "no BattleCore module ref" }
$pinv = New-Object dnlib.DotNet.MethodDefUser("bcr_port64_arena_base", [dnlib.DotNet.MethodSig]::CreateStatic($cor.IntPtr),
  [dnlib.DotNet.MethodImplAttributes]::PreserveSig, [dnlib.DotNet.MethodAttributes]"Public, Static, HideBySig, PinvokeImpl")
$pinv.ImplMap = New-Object dnlib.DotNet.ImplMapUser($modRef, "bcr_port64_arena_base", [dnlib.DotNet.PInvokeAttributes]"CallConvCdecl, NoMangle")
$t.Methods.Add($pinv)

$readInt32 = New-Object dnlib.DotNet.MemberRefUser($bc, "ReadInt32", [dnlib.DotNet.MethodSig]::CreateStatic($cor.Int32, [dnlib.DotNet.TypeSig[]]@($cor.IntPtr)), $marshalRef)
$toInt64 = New-Object dnlib.DotNet.MemberRefUser($bc, "ToInt64", [dnlib.DotNet.MethodSig]::CreateInstance($cor.Int64), $intPtrRef)
$ctorI8 = New-Object dnlib.DotNet.MemberRefUser($bc, ".ctor", [dnlib.DotNet.MethodSig]::CreateInstance($cor.Void, [dnlib.DotNet.TypeSig[]]@($cor.Int64)), $intPtrRef)
$zero = New-Object dnlib.DotNet.MemberRefUser($bc, "Zero", (New-Object dnlib.DotNet.FieldSig($cor.IntPtr)), $intPtrRef)

$rp = New-Object dnlib.DotNet.MethodDefUser("ReadPtr", [dnlib.DotNet.MethodSig]::CreateStatic($cor.IntPtr, [dnlib.DotNet.TypeSig[]]@($cor.IntPtr)),
  [dnlib.DotNet.MethodImplAttributes]::IL, [dnlib.DotNet.MethodAttributes]"Public, Static, HideBySig")
$body = New-Object dnlib.DotNet.Emit.CilBody
$vVal = New-Object dnlib.DotNet.Emit.Local($cor.Int32)
$vBase = New-Object dnlib.DotNet.Emit.Local($cor.IntPtr)
[void]$body.Variables.Add($vVal); [void]$body.Variables.Add($vBase)
$body.InitLocals = $true
$I = $body.Instructions
$lblNonZero = $OC::Call.ToInstruction([dnlib.DotNet.IMethod]$pinv)
$I.Add($OC::Ldarg_0.ToInstruction())
$I.Add($OC::Call.ToInstruction([dnlib.DotNet.IMethod]$readInt32))
$I.Add($OC::Stloc.ToInstruction($vVal))
$I.Add($OC::Ldloc.ToInstruction($vVal))
$I.Add($OC::Brtrue.ToInstruction($lblNonZero))
$I.Add($OC::Ldsfld.ToInstruction([dnlib.DotNet.IField]$zero))
$I.Add($OC::Ret.ToInstruction())
$I.Add($lblNonZero)
$I.Add($OC::Stloc.ToInstruction($vBase))
$I.Add($OC::Ldloca.ToInstruction($vBase))
$I.Add($OC::Call.ToInstruction([dnlib.DotNet.IMethod]$toInt64))
$I.Add($OC::Ldloc.ToInstruction($vVal))
$I.Add($OC::Conv_U8.ToInstruction())
$I.Add($OC::Add.ToInstruction())
$I.Add($OC::Newobj.ToInstruction([dnlib.DotNet.IMethod]$ctorI8))
$I.Add($OC::Ret.ToInstruction())
$rp.Body = $body
$t.Methods.Add($rp)
$bc.Write($BcOut)

# ---------- 2. Assembly-CSharp ----------
$bc2 = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($BcOut))
$rpDef = $bc2.Find("BandaiNamco.BattleCore.Port64Guest", $false).FindMethod("ReadPtr")
$ac = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($AcIn))
$imp = New-Object dnlib.DotNet.Importer($ac)
$rpRef = $imp.Import([dnlib.DotNet.IMethod]$rpDef)
$n = 0
foreach ($ty in $ac.GetTypes()) { foreach ($m in $ty.Methods) {
  if ($Sites -notcontains ($ty.FullName + "::" + $m.Name) -or -not $m.HasBody) { continue }
  foreach ($ins in $m.Body.Instructions) { $o = ""; try { $o = $ins.Operand.FullName } catch {}
    if ($o -eq "System.IntPtr System.Runtime.InteropServices.Marshal::ReadIntPtr(System.IntPtr)") { $ins.Operand = $rpRef; $n++ } } } }
if ($n -ne $Sites.Count) { throw "expected $($Sites.Count) ReadIntPtr sites, patched $n" }
$ac.Write($AcOut)
"patched $n ReadIntPtr sites; Port64Guest added"
# sanity: reload both
[void][dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($AcOut))
