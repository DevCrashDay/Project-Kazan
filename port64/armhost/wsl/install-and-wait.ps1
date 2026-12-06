param(
  [string]$Serial = "127.0.0.1:6610",
  [string]$Apk = "port64\armhost\apk\out\armhost.apk",
  [int]$MaxWaitSec = 420
)
$ErrorActionPreference = "Stop"
$apkFull = [System.IO.Path]::GetFullPath($Apk)

function Get-LastUpdate {
    $raw = adb -s $Serial shell "dumpsys package com.kzn.armhost | grep lastUpdateTime" 2>&1 | Out-String
    if ($raw -match 'lastUpdateTime=([0-9\-]+ [0-9:]+)') { return $Matches[1].Trim() }
    return ""
}
function Get-CodePath {
    $raw = adb -s $Serial shell "dumpsys package com.kzn.armhost | grep codePath" 2>&1 | Out-String
    if ($raw -match 'codePath=(\S+)') { return $Matches[1].Trim() }
    return ""
}

$before = Get-LastUpdate
$pathBefore = Get-CodePath
Write-Host ("before install : lastUpdateTime=[$before] codePath=[$pathBefore]")
Write-Host ("apk            : $apkFull (" + (Get-Item $apkFull).Length + " bytes, " + (Get-Item $apkFull).LastWriteTime + ")")
Write-Host ("apk sha256     : " + (Get-FileHash $apkFull -Algorithm SHA256).Hash)

$t0 = Get-Date
$out = adb -s $Serial install -r -t $apkFull 2>&1 | Out-String
Write-Host ("install output : " + $out.Trim())
Write-Host ("install returned after " + [int]((Get-Date) - $t0).TotalSeconds + " s")

$deadline = (Get-Date).AddSeconds($MaxWaitSec)
$unused = 0
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 10
    $now = Get-LastUpdate
    $p = Get-CodePath
    $elapsed = [int]((Get-Date) - $t0).TotalSeconds
    if ($now -ne $before -or $p -ne $pathBefore) {
        Write-Host ("COMMIT at t+" + $elapsed + " s : lastUpdateTime=[$now] codePath=[$p]")
        $before = $now
        $pathBefore = $p
        $unused++
        if ($unused -ge 1) {
            # keep watching a little longer to catch a second, unexpected commit
            $extraEnd = (Get-Date).AddSeconds(90)
            Write-Host "watching 90 s more for any further commit..."
            while ((Get-Date) -lt $extraEnd) {
                Start-Sleep -Seconds 10
                $n2 = Get-LastUpdate
                $p2 = Get-CodePath
                if ($n2 -ne $before -or $p2 -ne $pathBefore) {
                    Write-Host ("EXTRA COMMIT at t+" + [int]((Get-Date) - $t0).TotalSeconds + " s : lastUpdateTime=[$n2] codePath=[$p2]")
                    $before = $n2
                    $pathBefore = $p2
                }
            }
            break
        }
    }
}
Write-Host "done polling"
