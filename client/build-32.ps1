# 32-bit-only APK (old Mono route): TekkenOnline.dll -> decoded game -> apktool b -> release sign.
# The public player build is the 64-bit route (port64/scripts/build-release.sh), which also
# carries the 32-bit slice. Use this for quick armeabi-v7a-only test builds.
#   powershell -ExecutionPolicy Bypass -File client\build-32.ps1 [-SkipCompile] [-Out releases\x.apk]
param(
    [switch]$SkipCompile,
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$game = Join-Path $root 'game\decoded\tekken'
$managed = Join-Path $game 'assets\bin\Data\Managed'
$tc = Join-Path $root 'toolchain'
$ks = Join-Path $root 'signing\tekken-release.jks'
$pwFile = Join-Path $root 'signing\keystore-password.txt'
$work = Join-Path $root 'client\build'
if (-not $Out) { $Out = Join-Path $root ('releases\tekken32-' + (Get-Date -Format 'yyyyMMdd-HHmm') + '.apk') }
foreach ($p in $game, $ks, $pwFile) { if (-not (Test-Path $p)) { throw "missing $p" } }
New-Item -ItemType Directory -Force $work | Out-Null

if (-not $SkipCompile) {
    $dll = Join-Path $work 'TekkenOnline.dll'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'online\compile.ps1') -Out $dll -Managed $managed
    if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
    Copy-Item -Force $dll (Join-Path $managed 'TekkenOnline.dll')
}

$unsigned = Join-Path $work 'tekken32-unsigned.apk'
& java -Xmx4g -jar (Join-Path $tc 'apktool_3.0.3.jar') b $game -o $unsigned
if ($LASTEXITCODE -ne 0) { throw 'apktool b failed' }

$pw = (Get-Content $pwFile -First 1).Trim()
$signDir = Join-Path $work 'signed'
Remove-Item -Recurse -Force $signDir -ErrorAction SilentlyContinue
& java -Xmx1200m -jar (Join-Path $tc 'uber-apk-signer-1.3.0.jar') -a $unsigned -o $signDir --ks $ks --ksAlias tekken --ksPass $pw --ksKeyPass $pw | Out-Null
$pw = $null
if ($LASTEXITCODE -ne 0) { throw 'signing failed' }
$signed = Get-ChildItem $signDir -Filter '*.apk' | Select-Object -First 1
Move-Item -Force $signed.FullName $Out
Write-Output "built $Out"
