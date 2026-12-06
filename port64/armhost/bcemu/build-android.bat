@echo off
rem Builds the arm64-v8a libBattleCore.so shim on Windows.
rem Usage: build-android.bat <spec.json> [out folder]
rem Needs: Android NDK (set ANDROID_NDK_HOME, e.g. C:\Android\ndk\27.2.12479018;
rem        download: https://developer.android.com/ndk/downloads), Python 3.
rem cmake, ninja and the Unicorn source are fetched with pip on first run.
setlocal
if "%~1"=="" (echo Usage: build-android.bat ^<spec.json^> [out folder] & exit /b 2)
if "%ANDROID_NDK_HOME%"=="" (echo Set ANDROID_NDK_HOME to your NDK folder first. & exit /b 2)
set HERE=%~dp0
set OUT=%~2
if "%OUT%"=="" set OUT=%HERE%out
set WORK=%HERE%build-work
if not exist "%WORK%" mkdir "%WORK%"

python -m pip install --quiet cmake ninja || exit /b 1
if not exist "%WORK%\unicorn-2.1.4\src\CMakeLists.txt" (
  python -m pip download unicorn==2.1.4 --no-binary :all: --no-deps -d "%WORK%" || exit /b 1
  tar -xzf "%WORK%\unicorn-2.1.4.tar.gz" -C "%WORK%" || exit /b 1
)
python "%HERE%gen_shim.py" "%~1" > "%WORK%\shim_exports.inc" || exit /b 1

python -m cmake -S "%HERE%." -B "%WORK%\build" -G Ninja ^
  -DCMAKE_TOOLCHAIN_FILE="%ANDROID_NDK_HOME%\build\cmake\android.toolchain.cmake" ^
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-21 -DCMAKE_BUILD_TYPE=Release ^
  -DUNICORN_SRC="%WORK%\unicorn-2.1.4\src" -DSHIM_EXPORTS_DIR="%WORK%" || exit /b 1
python -m cmake --build "%WORK%\build" || exit /b 1

if not exist "%OUT%" mkdir "%OUT%"
copy /y "%WORK%\build\libBattleCore.so" "%OUT%\libBattleCore.so" >nul
echo Built %OUT%\libBattleCore.so
echo Next: put it in lib\arm64-v8a\ and copy the original lib\armeabi-v7a\libBattleCore.so
echo       to lib\arm64-v8a\libBattleCore_arm32.so in the same build folder.
