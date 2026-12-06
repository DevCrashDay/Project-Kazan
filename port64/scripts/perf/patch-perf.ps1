# port64 performance plan: managed patches on the game's Assembly-CSharp.dll (dnlib). Idempotent check:
# refuses an assembly that already references TekkenPerf.
#
#  phase 0  every per-frame method (Update, LateUpdate, FixedUpdate, OnGUI; instance, non-virtual,
#           void(), not in a generic type) is renamed to <Name>__p64 and replaced by a wrapper with the
#           original name:   if (!Probe.On) { orig(); return; }  t = Probe.Now(); orig(); Probe.Add(id, t);
#           Unity finds messages by name, so the wrapper is what it calls. Ids/names go to ProbeNames.cs
#           (compiled into TekkenPerf.dll by build-perf.ps1).
#  phase 3  BattleCoreMain.OnGUI is removed: its body only reads BCInterfaceUnity.s_instance and returns
#           (checked instruction by instruction below), but any OnGUI makes Unity run the IMGUI layout and
#           repaint passes every frame of every fight.
#
# Usage: patch-perf.ps1 -In <Assembly-CSharp.dll> -Out <dll> -Names <ProbeNames.cs>
param([Parameter(Mandatory)][string]$In, [Parameter(Mandatory)][string]$Out, [Parameter(Mandatory)][string]$Names)
$ErrorActionPreference = "Stop"
$Dnlib = "$PSScriptRoot\..\..\..\toolchain\dnlib\dnlib.dll"
if (-not ('dnlib.DotNet.ModuleDefMD' -as [type])) { [void][System.Reflection.Assembly]::Load([System.IO.File]::ReadAllBytes($Dnlib)) }
$OC = [dnlib.DotNet.Emit.OpCodes]
$mod = [dnlib.DotNet.ModuleDefMD]::Load([System.IO.File]::ReadAllBytes($In))
foreach ($r in $mod.GetAssemblyRefs()) { if ($r.Name -eq "TekkenPerf") { throw "already patched (references TekkenPerf)" } }
$cor = $mod.CorLibTypes

# ---- phase 3: BattleCoreMain.OnGUI -------------------------------------------------------------
$bcm = $mod.Find("BandaiNamco.BNSFight.BattleCoreMain", $false)
$og = $bcm.Methods | Where-Object { $_.Name -eq "OnGUI" } | Select-Object -First 1
if ($og) {
  $ins = $og.Body.Instructions
  $shape = ($ins.Count -eq 5) -and ([string]$ins[0].Operand -match "BCInterfaceUnity::GetInstance\(\)$") -and
           ($ins[1].OpCode.Code -eq "Stloc_0") -and ($ins[2].OpCode.Code -eq "Ldloc_0") -and
           ($ins[3].OpCode.Code -eq "Brfalse") -and ($ins[4].OpCode.Code -eq "Ret")
  $gi = $mod.Find("BandaiNamco.BNSFight.BCInterfaceUnity", $false).Methods | Where-Object { $_.Name -eq "GetInstance" } | Select-Object -First 1
  $giShape = ($gi.Body.Instructions.Count -eq 2) -and ($gi.Body.Instructions[0].OpCode.Code -eq "Ldsfld") -and ($gi.Body.Instructions[1].OpCode.Code -eq "Ret")
  if ($shape -and $giShape) { [void]$bcm.Methods.Remove($og); "removed BattleCoreMain.OnGUI (no-op body)" }
  else { "BattleCoreMain.OnGUI does not have the expected no-op shape: kept" }
}

# ---- phase 0: probe wrappers -------------------------------------------------------------------
$asmRef = New-Object dnlib.DotNet.AssemblyRefUser("TekkenPerf", (New-Object System.Version(0, 0, 0, 0)))
$probe = New-Object dnlib.DotNet.TypeRefUser($mod, "TekkenPerf", "Probe", $asmRef)
$fOn = New-Object dnlib.DotNet.MemberRefUser($mod, "On", (New-Object dnlib.DotNet.FieldSig($cor.Boolean)), $probe)
$mNow = New-Object dnlib.DotNet.MemberRefUser($mod, "Now", [dnlib.DotNet.MethodSig]::CreateStatic($cor.Int64), $probe)
$mAdd = New-Object dnlib.DotNet.MemberRefUser($mod, "Add",
  [dnlib.DotNet.MethodSig]::CreateStatic($cor.Void, [dnlib.DotNet.TypeSig[]]@($cor.Int32, $cor.Int64)), $probe)

$nameList = New-Object System.Collections.Generic.List[string]
$skipped = @{ virtual = 0; generic = 0; signature = 0 }
$targets = @('Update', 'LateUpdate', 'FixedUpdate', 'OnGUI')
foreach ($t in @($mod.GetTypes())) {
  if ($t.IsInterface) { continue }
  foreach ($m in @($t.Methods)) {
    if ($targets -notcontains [string]$m.Name) { continue }
    if ($m.IsStatic -or $m.IsAbstract -or -not $m.HasBody) { continue }
    if ($m.MethodSig.Params.Count -ne 0 -or $m.MethodSig.RetType.ElementType -ne [dnlib.DotNet.ElementType]::Void -or $m.HasGenericParameters) { $skipped.signature++; continue }
    if ($m.IsVirtual) { $skipped.virtual++; continue }
    if ($t.HasGenericParameters -or ($t.DeclaringType -and $t.DeclaringType.HasGenericParameters)) { $skipped.generic++; continue }
    $id = $nameList.Count
    $nameList.Add([string]$t.FullName + "::" + [string]$m.Name)
    $orig = [string]$m.Name
    $m.Name = $orig + "__p64"
    $w = New-Object dnlib.DotNet.MethodDefUser($orig, [dnlib.DotNet.MethodSig]::CreateInstance($cor.Void),
           [dnlib.DotNet.MethodImplAttributes]::IL, $m.Attributes)
    $b = New-Object dnlib.DotNet.Emit.CilBody
    $tLocal = New-Object dnlib.DotNet.Emit.Local($cor.Int64)
    [void]$b.Variables.Add($tLocal)
    $I = $b.Instructions
    $lbl = $OC::Call.ToInstruction([dnlib.DotNet.IMethod]$mNow)
    $I.Add($OC::Ldsfld.ToInstruction([dnlib.DotNet.IField]$fOn))
    $I.Add($OC::Brtrue.ToInstruction($lbl))
    $I.Add($OC::Ldarg_0.ToInstruction())
    $I.Add($OC::Call.ToInstruction([dnlib.DotNet.IMethod]$m))
    $I.Add($OC::Ret.ToInstruction())
    $I.Add($lbl)
    $I.Add($OC::Stloc.ToInstruction($tLocal))
    $I.Add($OC::Ldarg_0.ToInstruction())
    $I.Add($OC::Call.ToInstruction([dnlib.DotNet.IMethod]$m))
    $I.Add($OC::Ldc_I4.ToInstruction([int]$id))
    $I.Add($OC::Ldloc.ToInstruction($tLocal))
    $I.Add($OC::Call.ToInstruction([dnlib.DotNet.IMethod]$mAdd))
    $I.Add($OC::Ret.ToInstruction())
    $b.SimplifyBranches(); $b.OptimizeBranches()
    $w.Body = $b
    $t.Methods.Add($w)
  }
}
$mod.Write($Out)
"wrapped $($nameList.Count) per-frame methods; skipped: virtual=$($skipped.virtual) generic=$($skipped.generic) signature=$($skipped.signature)"

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine("// GENERATED by port64/scripts/perf/patch-perf.ps1 - do not edit")
[void]$sb.AppendLine("namespace TekkenPerf { public static partial class Probe {")
[void]$sb.AppendLine("  public const int Count = $($nameList.Count);")
[void]$sb.AppendLine("  public static readonly string[] Names = new string[] {")
foreach ($n in $nameList) { [void]$sb.AppendLine('    "' + ($n -replace '\\', '\\\\' -replace '"', '\"') + '",') }
[void]$sb.AppendLine("  };")
[void]$sb.AppendLine("} }")
[System.IO.File]::WriteAllText($Names, $sb.ToString())
"wrote $Names"
