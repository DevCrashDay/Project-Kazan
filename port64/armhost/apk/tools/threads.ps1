# Show what each thread of the guest process is blocked on.
param([string]$Target = "0")
$pid_ = if ($Target -eq "0") { (adb -s 127.0.0.1:6610 shell pidof com.kzn.armhost:proxy).Trim() } else { $Target }
Write-Host "pid $pid_"
$tasks = (adb -s 127.0.0.1:6610 shell "ls /proc/$pid_/task") -split "`n"
foreach ($t in $tasks) {
    $t = $t.Trim()
    if (-not $t) { continue }
    $comm = (adb -s 127.0.0.1:6610 shell "cat /proc/$pid_/task/$t/comm").Trim()
    $wchan = (adb -s 127.0.0.1:6610 shell "cat /proc/$pid_/task/$t/wchan").Trim()
    $stat = (adb -s 127.0.0.1:6610 shell "cat /proc/$pid_/task/$t/stat").Trim()
    $state = ($stat -split ' ')[2]
    Write-Host ("{0,6} {1,-18} {2} {3}" -f $t, $comm, $state, $wchan)
}
