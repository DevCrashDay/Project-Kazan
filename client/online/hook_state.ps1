# Hooks cloud save into TekkenOffline.dll (TekkenOffline.State):
#   State.Load(dir): first calls CloudSave.BeforeLoad(dir)
#   State.Save():    returns early when CloudSave.AllowSave() is false, calls CloudSave.OnSaved() before returning
# Same approach as hook_apk.ps1. Idempotent.
# Usage: powershell -ExecutionPolicy Bypass -File hook_state.ps1 -Managed <dir with TekkenOffline.dll + TekkenOnline.dll>
param(
    [Parameter(Mandatory)][string]$Managed,
    [string]$Cecil = "$PSScriptRoot\..\..\toolchain\cecil\lib\net40\Mono.Cecil.dll"
)
$ErrorActionPreference = "Stop"
[Reflection.Assembly]::Load([IO.File]::ReadAllBytes($Cecil)) | Out-Null
$OC = [Mono.Cecil.Cil.OpCodes]

$offPath = Join-Path $Managed "TekkenOffline.dll"
$onPath = Join-Path $Managed "TekkenOnline.dll"
$resolver = New-Object Mono.Cecil.DefaultAssemblyResolver
$resolver.AddSearchDirectory($Managed)
$rp = New-Object Mono.Cecil.ReaderParameters
$rp.AssemblyResolver = $resolver
$rp.InMemory = $true
$off = [Mono.Cecil.AssemblyDefinition]::ReadAssembly($offPath, $rp)
$on = [Mono.Cecil.AssemblyDefinition]::ReadAssembly($onPath, $rp)

$cs = $on.MainModule.GetType("TekkenOffline.CloudSave")
if (-not $cs) { throw "TekkenOffline.CloudSave not found in TekkenOnline.dll" }
function M($name) { $m = $cs.Methods | Where-Object { $_.Name -eq $name }; if (-not $m) { throw "CloudSave.$name missing" }; $off.MainModule.ImportReference($m) }
$beforeLoad = M "BeforeLoad"
$allowSave = M "AllowSave"
$onSaved = M "OnSaved"

$state = $off.MainModule.GetType("TekkenOffline.State")
$load = $state.Methods | Where-Object { $_.Name -eq "Load" -and $_.Parameters.Count -eq 1 }
$save = $state.Methods | Where-Object { $_.Name -eq "Save" -and $_.Parameters.Count -eq 0 }
if (-not $load -or -not $save) { throw "State.Load(string) / State.Save() not found" }

function IsHooked($method, $name) {
    foreach ($ins in $method.Body.Instructions) {
        if ($ins.OpCode -eq $OC::Call -and $ins.Operand.Name -eq $name -and $ins.Operand.DeclaringType.Name -eq "CloudSave") { return $true }
    }
    return $false
}

if (IsHooked $load "BeforeLoad") { Write-Output "State.Load already hooked" } else {
    $il = $load.Body.GetILProcessor()
    $first = $load.Body.Instructions[0]
    $il.InsertBefore($first, $il.Create($OC::Ldarg_0))
    $il.InsertBefore($first, $il.Create($OC::Call, $beforeLoad))
    Write-Output "hooked State.Load"
}

if (IsHooked $save "AllowSave") { Write-Output "State.Save already hooked" } else {
    $body = $save.Body
    $il = $body.GetILProcessor()
    # before every ret: call OnSaved, and send branches/leaves that targeted the ret to the call
    $rets = @($body.Instructions | Where-Object { $_.OpCode -eq $OC::Ret })
    foreach ($ret in $rets) {
        $call = $il.Create($OC::Call, $onSaved)
        $il.InsertBefore($ret, $call)
        foreach ($ins in $body.Instructions) {
            if ($ins.Operand -eq $ret -and $ins -ne $call) { $ins.Operand = $call }
        }
        foreach ($h in $body.ExceptionHandlers) {
            if ($h.HandlerEnd -eq $ret) { $h.HandlerEnd = $call }
            if ($h.TryEnd -eq $ret) { $h.TryEnd = $call }
        }
    }
    # prefix: if (!AllowSave()) return;
    $first = $body.Instructions[0]
    $il.InsertBefore($first, $il.Create($OC::Call, $allowSave))
    $il.InsertBefore($first, $il.Create($OC::Brtrue, $first))
    $il.InsertBefore($first, $il.Create($OC::Ret))
    Write-Output "hooked State.Save"
}
$off.Write($offPath)
Write-Output "wrote $offPath"
