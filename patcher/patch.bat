@echo off
rem Project Kazan patcher for Windows.
rem Put this file, kazan_patch.py, the .kzp patch and the original Tekken APK in one folder
rem and double-click it, or drag the original APK onto this file.
setlocal
cd /d "%~dp0"

set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY where python >nul 2>nul && set "PY=python"
if not defined PY (
  echo Python 3.8 or newer is required: https://www.python.org/downloads/
  pause
  exit /b 1
)

set "ORIG=%~1"
if not defined ORIG for %%f in (*.apk) do (
  echo %%~nxf| findstr /b /i "ProjectKazan" >nul || if not defined ORIG set "ORIG=%%f"
)
if not defined ORIG (
  echo Put the original Tekken APK next to patch.bat, or drag the APK onto patch.bat.
  pause
  exit /b 1
)

set "KZP="
for %%f in (*.kzp) do set "KZP=%%f"
if not defined KZP (
  echo No .kzp patch file found next to patch.bat.
  pause
  exit /b 1
)

%PY% kazan_patch.py "%ORIG%" "%KZP%"
pause
