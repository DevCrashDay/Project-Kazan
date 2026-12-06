# IL2CPP export of port64\unity\New Unity Project (both ABIs unless -Arm64Only).
#   powershell -ExecutionPolicy Bypass -File port64\scripts\unity-export.ps1 -Name export14
# Output: port64\unity\<Name>\New Unity Project (feed to build-release.sh); log: port64\unity\<Name>.log
param([Parameter(Mandatory)][string]$Name, [switch]$Arm64Only)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$u = Join-Path $root 'port64\unity'
$tmp = Join-Path $u 'tmp'
New-Item -ItemType Directory -Force $tmp | Out-Null
$env:TMP = $tmp; $env:TEMP = $tmp   # must be a normal folder or Java fails ("Zugriff verweigert")
$log = Join-Path $u "$Name.log"
$a = @('-batchmode', '-nographics', '-projectPath', (Join-Path $u 'New Unity Project'),
    '-executeMethod', 'Build.Android',
    '-sdk', (Join-Path $root 'toolchain\android-sdk-win'),
    '-jdk', (Join-Path $root 'toolchain\jdk8\jdk8u512-b09'),
    '-out', (Join-Path $u $Name), '-logFile', $log)
if ($Arm64Only) { $a += @('-arch', 'arm64') }
$a = $a | ForEach-Object { if ($_ -match ' ') { '"' + $_ + '"' } else { $_ } }   # Start-Process splits on spaces
$p = Start-Process -FilePath 'C:\Program Files\Unity\Editor\Unity.exe' -ArgumentList $a -Wait -PassThru -NoNewWindow
$res = Select-String -Path $log -Pattern 'BUILD-RESULT:' | Select-Object -Last 1
Write-Output ("exit {0}  {1}" -f $p.ExitCode, $res.Line)
if ($p.ExitCode -ne 0) { Get-Content $log -Tail 30; exit 1 }
