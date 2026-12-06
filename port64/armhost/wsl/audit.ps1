param([string]$Path, [string]$Tag = "")
$lines = Get-Content $Path
Write-Host ("total lines      : " + $lines.Count)
$nr = $lines | Select-String -Pattern 'java->guest nativeRender' -SimpleMatch
Write-Host ("nativeRender     : " + @($nr).Count)
if (@($nr).Count -gt 0) {
    Write-Host ("  first          : " + $nr[0].Line)
    Write-Host ("  last           : " + $nr[-1].Line)
    $pids = @{}
    foreach ($m in $nr) {
        if ($m.Line -match '\((\s*\d+)\)') { $p = $Matches[1].Trim(); $pids[$p] = 1 + ($pids[$p] | ForEach-Object { $_ }) }
    }
    foreach ($k in $pids.Keys) { Write-Host ("  pid " + $k + " : " + $pids[$k]) }
}
$sw = $lines | Select-String -Pattern 'eglSwapBuffers #' -SimpleMatch
Write-Host ("swap-log lines   : " + @($sw).Count)
if (@($sw).Count -gt 0) { Write-Host ("  last           : " + $sw[-1].Line) }
$gf = $lines | Select-String -Pattern 'gl frame' -SimpleMatch
Write-Host ("gl frame lines   : " + @($gf).Count)
$st = $lines | Select-String -Pattern 'nativeRender was stopped' -SimpleMatch
Write-Host ("stopped mid-frame: " + @($st).Count)
$tags = @{}
foreach ($l in $lines) {
    if ($l -match '^\d\d-\d\d \d\d:\d\d:\d\d\.\d+ ([VDIWEF])/(\S+)\s+\(') { $t = $Matches[2]; $tags[$t] = 1 + ($tags[$t] | ForEach-Object { $_ }) }
}
Write-Host "top tags:"
$tags.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 12 | ForEach-Object { Write-Host ("  " + $_.Key + " " + $_.Value) }
