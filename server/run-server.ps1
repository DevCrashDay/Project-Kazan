# Runs the Tekken server from this folder as a detached background process.
#   .\run-server.ps1                            start (no-op if already running)
#   .\run-server.ps1 -Stop                      stop
#   .\run-server.ps1 -Status                    pid, port, health
#   .\run-server.ps1 -Port 17531 -Data <dir>    test instance on a copy of the data
#
# Code = this folder. Data = .\data (tekken.db, secret.key, patch_base, backups,
# logs, vs_logs; gitignored) so players keep their accounts and ratings.
[CmdletBinding()]
param([switch]$Stop, [switch]$Status, [int]$Port = 17500, [string]$Data = '')

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$data = if ($Data) { (Resolve-Path $Data).Path } else { Join-Path $here 'data' }
$pidFile = Join-Path $data 'server.pid'
$logDir = Join-Path $data 'logs'
$port = $Port

function Get-Running {
    if (-not (Test-Path $pidFile)) { return $null }
    $id = (Get-Content $pidFile -First 1).Trim()
    if (-not $id) { return $null }
    $p = Get-Process -Id $id -ErrorAction SilentlyContinue
    if ($p) { return $p }
    return $null
}

if ($Stop) {
    $p = Get-Running
    if (-not $p) { Write-Output 'not running'; return }
    # Windows Stop-Process is TerminateProcess, not SIGTERM: the SQLite WAL survives
    # it (it is crash-safe by design), but an in-flight request is lost. Stop it when
    # nobody is mid-fight rather than during a playtest.
    Stop-Process -Id $p.Id
    $p.WaitForExit(15000) | Out-Null
    Remove-Item $pidFile -ErrorAction SilentlyContinue
    Write-Output ("stopped pid {0}" -f $p.Id)
    return
}

if ($Status) {
    $p = Get-Running
    if (-not $p) { Write-Output 'not running'; return }
    $listen = Get-NetTCPConnection -OwningProcess $p.Id -State Listen -ErrorAction SilentlyContinue
    Write-Output ("pid {0}  up since {1:HH:mm:ss}  RAM {2} MB  listen {3}" -f `
        $p.Id, $p.StartTime, [int]($p.WorkingSet64 / 1MB),
        (($listen | ForEach-Object { "$($_.LocalAddress):$($_.LocalPort)" }) -join ', '))
    try { Write-Output ("health: " + (Invoke-WebRequest "http://127.0.0.1:$port/v1/health" -UseBasicParsing -TimeoutSec 5).Content) }
    catch { Write-Output ("health: FAILED ({0})" -f $_.Exception.Message) }
    return
}

$existing = Get-Running
if ($existing) { Write-Output ("already running, pid {0}" -f $existing.Id); return }

# A fresh data folder gets a new tekken.db and secret.key on first start.
New-Item -ItemType Directory -Path $data -Force | Out-Null
New-Item -ItemType Directory -Path $logDir -Force | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$out = Join-Path $logDir "server-$stamp.log"
$err = Join-Path $logDir "server-$stamp.err.log"

$env:PYTHONUNBUFFERED = '1'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:PYTHONIOENCODING = 'utf-8'

$py = (Get-Command python -ErrorAction SilentlyContinue | Where-Object { $_.Source -notlike '*WindowsApps*' } | Select-Object -First 1).Source
if (-not $py) { throw "Python 3.10+ not found on PATH (install it from python.org and tick 'Add to PATH')" }
$argv = @('-u', (Join-Path $here 'server.py'),
    '--host', '0.0.0.0', '--port', $port, '--trust-proxy',
    '--db', (Join-Path $data 'tekken.db'),
    '--secret', (Join-Path $data 'secret.key'),
    '--patch-base', (Join-Path $data 'patch_base'))

$p = Start-Process -FilePath $py -ArgumentList $argv -WorkingDirectory $data `
    -WindowStyle Hidden -RedirectStandardOutput $out -RedirectStandardError $err -PassThru
$p.Id | Set-Content $pidFile

for ($i = 0; $i -lt 40; $i++) {
    Start-Sleep -Milliseconds 250
    try {
        $h = (Invoke-WebRequest "http://127.0.0.1:$port/v1/health" -UseBasicParsing -TimeoutSec 2).Content
        if ($h -match '"ok":true') {
            Write-Output ("started pid {0} on port {1}, data {2}" -f $p.Id, $port, $data)
            Write-Output ("health: {0}" -f $h)
            Write-Output ("log: {0}" -f $out)
            return
        }
    } catch { }
    if ($p.HasExited) { break }
}
Write-Output ("FAILED to become healthy; see {0} and {1}" -f $out, $err)
if (Test-Path $err) { Get-Content $err -Tail 20 }
