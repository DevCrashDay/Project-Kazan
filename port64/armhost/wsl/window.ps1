param([string]$Path, [string]$From = "", [string]$To = "")
$lines = Get-Content $Path
foreach ($l in $lines) {
    if ($From -and ($l -lt $From)) { continue }
    if ($To   -and ($l -gt $To))   { break }
    if ($l -match 'svc: cacheflush') { continue }
    if ($l -match 'memset\(0, 0, 0\)') { continue }
    if ($l -match 'opened "') { continue }
    Write-Host $l
}
