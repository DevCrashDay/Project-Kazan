# Build the arm64 host runtime with NDK r16b.
#
# Two steps on purpose: clang's *driver* cannot spawn the linker in this
# sandbox ("unable to execute command: program not executable"), but clang -c
# and invoking aarch64-linux-android-ld directly both work. So: compile to .o
# with clang, link with ld. Verified: produces ELF64 class=2 machine=0xb7.
#
#   pwsh -File port64/armhost/host/build.ps1

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$ndk = Join-Path $root '..\ndk\android-ndk-r16b' | Resolve-Path
$bin = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin'
$ld = Join-Path $ndk 'toolchains\aarch64-linux-android-4.9\prebuilt\windows-x86_64\bin\aarch64-linux-android-ld.exe'
$clang = Join-Path $bin 'clang.exe'

# clang writes temporary files to %TEMP%; redirect it somewhere writable.
$tmp = Join-Path $PSScriptRoot 'tmp'
New-Item -ItemType Directory -Force $tmp | Out-Null
$env:TMP = $tmp
$env:TEMP = $tmp

$src = Join-Path $PSScriptRoot 'src'
$obj = Join-Path $PSScriptRoot 'obj'
New-Item -ItemType Directory -Force $obj | Out-Null

$sources = Get-ChildItem $src -File | Where-Object { $_.Extension -in ".c", ".cpp" }
$objects = @()
foreach ($s in $sources) {
    $out = Join-Path $obj ($s.BaseName + '.o')
    Write-Host "cc  $($s.Name)"
    & $clang --target=aarch64-linux-android21 -fPIC -O2 -c -o $out $s.FullName
    if ($LASTEXITCODE -ne 0) { throw "compile failed: $($s.Name)" }
    $objects += $out
}

$lib = Join-Path $PSScriptRoot 'libhost.so'
Write-Host "link $lib"
& $ld -shared -nostdlib -o $lib @objects
if ($LASTEXITCODE -ne 0) { throw "link failed" }

$bytes = [System.IO.File]::ReadAllBytes($lib)
Write-Host ("ok: {0:N0} bytes, machine=0x{1:x}" -f $bytes.Length,
            [BitConverter]::ToUInt16($bytes, 18))
