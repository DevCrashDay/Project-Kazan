# armeabi-v7a slice: the 32-bit slice runs the ORIGINAL libBattleCore (real 32-bit pointers, no
# bcr_port64_arena_base export). Prefixes Port64Guest.ReadPtr with
#     if (IntPtr.Size == 4) return Marshal.ReadIntPtr(p);
# IL2CPP compiles IntPtr.Size per ABI, so arm64 keeps the guest-arena path and armv7 never calls
# into the recompiled engine's export. Idempotent; patches the DLL in place.
# Usage: powershell -ExecutionPolicy Bypass -File patch-guest-ptrs-v7.ps1 -Bc <BattleCoreCL.dll>
param([Parameter(Mandatory)][string]$Bc)
$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$OC = [dnlib.DotNet.Emit.OpCodes]

$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($Bc))
$t = $mod.Find("BandaiNamco.BattleCore.Port64Guest", $false)
if (-not $t) { throw "Port64Guest missing: run patch-guest-ptrs.ps1 first" }
$rp = $t.FindMethod("ReadPtr")
$I = $rp.Body.Instructions
$first = $I[0]
$op = ""; try { $op = $first.Operand.FullName } catch {}
if ($op -eq "System.Int32 System.IntPtr::get_Size()") { "ReadPtr already has the 32-bit branch"; return }

$cor = $mod.CorLibTypes
$intPtrRef = $cor.IntPtr.TypeDefOrRef
$marshalRef = New-Object dnlib.DotNet.TypeRefUser($mod, "System.Runtime.InteropServices", "Marshal", $cor.AssemblyRef)
$getSize = New-Object dnlib.DotNet.MemberRefUser($mod, "get_Size", [dnlib.DotNet.MethodSig]::CreateStatic($cor.Int32), $intPtrRef)
$readIntPtr = New-Object dnlib.DotNet.MemberRefUser($mod, "ReadIntPtr",
  [dnlib.DotNet.MethodSig]::CreateStatic($cor.IntPtr, [dnlib.DotNet.TypeSig[]]@($cor.IntPtr)), $marshalRef)

$pre = @(
  $OC::Call.ToInstruction([dnlib.DotNet.IMethod]$getSize),
  $OC::Ldc_I4_4.ToInstruction(),
  $OC::Bne_Un.ToInstruction($first),
  $OC::Ldarg_0.ToInstruction(),
  $OC::Call.ToInstruction([dnlib.DotNet.IMethod]$readIntPtr),
  $OC::Ret.ToInstruction())
for ($k = $pre.Count - 1; $k -ge 0; $k--) { $I.Insert(0, $pre[$k]) }
$rp.Body.SimplifyBranches(); $rp.Body.OptimizeBranches()

$tmp = $Bc + ".tmp"
$mod.Write($tmp)
$mod.Dispose()
Move-Item -Force $tmp $Bc
# reload and assert
$chk = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($Bc))
$i0 = $chk.Find("BandaiNamco.BattleCore.Port64Guest", $false).FindMethod("ReadPtr").Body.Instructions[0]
if ($i0.Operand.FullName -ne "System.Int32 System.IntPtr::get_Size()") { throw "patch did not stick" }
"ReadPtr: 32-bit branch added"
