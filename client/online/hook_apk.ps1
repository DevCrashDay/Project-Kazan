# Adds the data-patch hook to TekkenOffline.dll: Apk.ReadBytes(name) first asks
# Online.PatchFile(name) (in TekkenOnline.dll) and returns its bytes when it has a patched copy.
# Same idea as the one-line Cloud.On edit, done with Mono.Cecil so it can be scripted.
# Usage: powershell -ExecutionPolicy Bypass -File hook_apk.ps1 -Managed <...\assets\bin\Data\Managed>
param(
    [Parameter(Mandatory)][string]$Managed,
    [string]$Cecil = "$PSScriptRoot\..\..\toolchain\cecil\lib\net40\Mono.Cecil.dll"
)
$ErrorActionPreference = "Stop"
[Reflection.Assembly]::Load([IO.File]::ReadAllBytes($Cecil)) | Out-Null

$offPath = Join-Path $Managed "TekkenOffline.dll"
$onPath = Join-Path $Managed "TekkenOnline.dll"
$resolver = New-Object Mono.Cecil.DefaultAssemblyResolver
$resolver.AddSearchDirectory($Managed)
$rp = New-Object Mono.Cecil.ReaderParameters
$rp.AssemblyResolver = $resolver
$rp.InMemory = $true
$off = [Mono.Cecil.AssemblyDefinition]::ReadAssembly($offPath, $rp)
$on = [Mono.Cecil.AssemblyDefinition]::ReadAssembly($onPath, $rp)

$patchFile = $on.MainModule.GetType("TekkenOffline.Online").Methods | Where-Object { $_.Name -eq "PatchFile" }
if (-not $patchFile) { throw "Online.PatchFile not found in TekkenOnline.dll" }
$readBytes = $off.MainModule.GetType("TekkenOffline.Apk").Methods | Where-Object { $_.Name -eq "ReadBytes" }

$il = $readBytes.Body.GetILProcessor()
$first = $readBytes.Body.Instructions[0]
if ($first.OpCode -eq [Mono.Cecil.Cil.OpCodes]::Ldarg_0 -and $readBytes.Body.Instructions[1].Operand.Name -eq "PatchFile") {
    Write-Output "already hooked"; exit 0
}
$ref = $off.MainModule.ImportReference($patchFile)
$pop = $il.Create([Mono.Cecil.Cil.OpCodes]::Pop)
# ldarg.0; call PatchFile; dup; brfalse pop; ret; pop: pop; <original body>
$il.InsertBefore($first, $il.Create([Mono.Cecil.Cil.OpCodes]::Ldarg_0))
$il.InsertBefore($first, $il.Create([Mono.Cecil.Cil.OpCodes]::Call, $ref))
$il.InsertBefore($first, $il.Create([Mono.Cecil.Cil.OpCodes]::Dup))
$il.InsertBefore($first, $il.Create([Mono.Cecil.Cil.OpCodes]::Brfalse, $pop))
$il.InsertBefore($first, $il.Create([Mono.Cecil.Cil.OpCodes]::Ret))
$il.InsertBefore($first, $pop)
$off.Write($offPath)
Write-Output "hooked Apk.ReadBytes in $offPath"
