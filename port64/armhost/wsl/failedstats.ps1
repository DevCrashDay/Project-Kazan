param([string]$Path)
$fail = @{}
$ok = @{}
foreach ($l in Get-Content $Path) {
    if ($l -match 'stat\("([^"]*base\.apk/assets/[^"]*)"\) failed') {
        $p = $Matches[1]
        $n = $p.Substring($p.IndexOf('/assets/') + 8)
        $fail[$n] = 1 + ($fail[$n] | ForEach-Object { $_ })
    }
}
Write-Host ("distinct FAILED stat paths inside the APK: " + $fail.Count)
$fail.GetEnumerator() | Sort-Object Name | ForEach-Object {
    Write-Host ("  x{0,-3} {1}" -f $_.Value, $_.Key)
}
