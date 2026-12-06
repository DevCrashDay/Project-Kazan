param([string]$A, [string]$B)
function Analyze([string]$path) {
    $lines = Get-Content $path
    $big = @()
    foreach ($l in $lines) {
        if ($l -match 'heap: big alloc (\d+) KiB from (\S+)') {
            $big += [pscustomobject]@{ KiB = [int64]$Matches[1]; Site = $Matches[2] }
        }
    }
    $tot = ($big | Measure-Object -Property KiB -Sum).Sum
    Write-Host ("--- " + (Split-Path $path -Leaf))
    Write-Host ("big allocs    : " + $big.Count + "  total " + [math]::Round($tot/1024,1) + " MiB")
    Write-Host ("largest       : " + (($big | Measure-Object -Property KiB -Maximum).Maximum) + " KiB")
    $big | Sort-Object KiB -Descending | Select-Object -First 5 | ForEach-Object {
        Write-Host ("   {0,9} KiB  {1}" -f $_.KiB, $_.Site)
    }
    $oom = ($lines | Select-String -Pattern 'out of memory' -SimpleMatch).Count
    Write-Host ("out-of-memory : " + $oom)
    $alive = $lines | Select-String -Pattern 'alive:' | Select-Object -Last 1
    if ($alive) { Write-Host ("alive line    : " + $alive.Line) }
}
Analyze $A
Analyze $B
