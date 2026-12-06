param([string]$Path, [string]$Pattern = 'opened "')
$seen = @{}
foreach ($l in Get-Content $Path) {
    if ($l -notmatch 'opened "') { continue }
    if ($l -match 'opened "([^"]+)": (\d+) bytes, magic (\S+)') {
        $f = $Matches[1]; $n = [int64]$Matches[2]; $m = $Matches[3]
        if (-not $seen.ContainsKey($f)) { $seen[$f] = @{ n = $n; m = $m; c = 1 } }
        else { $seen[$f].c++ }
    }
}
Write-Host ("distinct opened files: " + $seen.Count)
$seen.GetEnumerator() | Sort-Object { $_.Value.n } | ForEach-Object {
    Write-Host ("{0,12}  magic {1,-8}  x{2,-3}  {3}" -f $_.Value.n, $_.Value.m, $_.Value.c, $_.Key)
}
