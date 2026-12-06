# Round 90 capture script - the versioned procedure the reviews asked for.
#
# Streams *every* logcat tag to a host file (no '-s' filter: rounds 84-86 lost
# Unity's and mono's own output that way), runs the activity for N seconds, then
# prints the numbers a round report needs. Device work happens on Windows
# because adb lives there.
#
#   pwsh -File run-capture.ps1 -Seconds 62 -Out port64\armhost\apk\out\log160.txt
#
param(
    [int]$Seconds = 62,
    [string]$Out = "port64\armhost\apk\out\log-capture.txt",
    [string]$Serial = "127.0.0.1:6610",
    [string]$Package = "com.kzn.armhost",
    [string]$Activity = "com.kzn.armhost/.ProxyActivity",
    [string[]]$Props = @()
)

$ErrorActionPreference = "Stop"
$Out = [System.IO.Path]::GetFullPath($Out)
if (Test-Path $Out) { Remove-Item $Out }

# `-Props NAME=VALUE` used to be sent as one argument (`setprop NAME=VALUE`),
# which Android rejects with a usage line: the run then had no probe and no
# thread dump while the script reported success. android's setprop takes two
# arguments, and a property that does not read back is treated as a failed
# capture rather than an empty one.
foreach ($p in $Props) {
    $kv = $p -split '=', 2
    if ($kv.Count -ne 2 -or -not $kv[0].Trim() -or -not $kv[1].Trim()) {
        Write-Host "props          : ERROR: '$p' is not NAME=VALUE" -ForegroundColor Red
        exit 1
    }
    $name = $kv[0].Trim()
    $value = $kv[1].Trim()
    adb -s $Serial shell setprop $name $value | Out-Null
    $got = (adb -s $Serial shell getprop $name | Out-String).Trim()
    if ($got -ne $value) {
        Write-Host "props          : ERROR: setprop $name $value did not take; getprop reads [$got]" -ForegroundColor Red
        exit 1
    }
    Write-Host "prop           : $name=$got"
}
adb -s $Serial shell am force-stop $Package
adb -s $Serial logcat -c

$logcat = Start-Process -FilePath "adb" `
    -ArgumentList "-s", $Serial, "logcat", "-v", "time" `
    -RedirectStandardOutput $Out -PassThru -NoNewWindow
Start-Sleep -Milliseconds 800
adb -s $Serial shell am start -n $Activity | Out-Null
Start-Sleep -Seconds $Seconds

$alive = (adb -s $Serial shell "ps -A -o NAME | grep armhost" | Out-String).Trim()
Stop-Process -Id $logcat.Id -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 500

$text = Get-Content $Out
function Count($pattern) { ($text | Select-String -Pattern $pattern -SimpleMatch).Count }
$total = Count "java->guest nativeRender"
$stopped = Count "nativeRender was stopped mid-frame"
Write-Host "log            : $Out"
Write-Host "seconds        : $Seconds"
Write-Host "nativeRender   : $total"
Write-Host "completed      : $($total - $stopped)   (whole run; use -v time to split at warm-up)"
Write-Host "out of memory  : $(Count 'out of memory')"
Write-Host "cpu error      : $(Count 'cpu error')"
Write-Host "host crash     : $(Count 'host crash')"
Write-Host "invalid CIL    : $(Count 'invalid CIL')"
Write-Host "alive          : [$alive]"
