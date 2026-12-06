# Builds the 64-bit libBattleCore.so shim (arm64-v8a) with the Android NDK:
#   cmake -S . -B build-android -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=%NDK%/build/cmake/android.toolchain.cmake \
#     -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-21 -DCMAKE_BUILD_TYPE=Release \
#     -DUNICORN_SRC=<unicorn 2.1.x source>/src -DSHIM_EXPORTS_DIR=<folder with shim_exports.inc>
#   cmake --build build-android
# (build-android.bat does exactly this.) Also builds on Linux for tests.
cmake_minimum_required(VERSION 3.16)
project(bcshim C)

set(UNICORN_SRC "" CACHE PATH "Unicorn 2.x source folder (the one containing its CMakeLists.txt)")
set(SHIM_EXPORTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/test" CACHE PATH "Folder containing the generated shim_exports.inc")
if(NOT EXISTS "${UNICORN_SRC}/CMakeLists.txt")
  message(FATAL_ERROR "Set UNICORN_SRC to the Unicorn source folder")
endif()

# Only the 32-bit ARM CPU: keeps the shim around 2 MB.
set(UNICORN_ARCH "arm" CACHE STRING "" FORCE)
set(UNICORN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UNICORN_LEGACY_STATIC_ARCHIVE OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory("${UNICORN_SRC}" unicorn EXCLUDE_FROM_ALL)

add_library(BattleCore SHARED shim_main.c arm32emu.c jni_bridge.c)
target_include_directories(BattleCore PRIVATE "${SHIM_EXPORTS_DIR}" "${UNICORN_SRC}/include" "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(BattleCore PRIVATE -O2 -fvisibility=hidden -Wall)
target_link_libraries(BattleCore PRIVATE unicorn m dl)
if(ANDROID)
  target_link_libraries(BattleCore PRIVATE log)
  # 16 KB page alignment (required on Android 15+ devices that use 16 KB pages)
  target_link_options(BattleCore PRIVATE -Wl,-z,max-page-size=16384 -Wl,--gc-sections -s)
else()
  find_package(JNI REQUIRED)
  target_include_directories(BattleCore PRIVATE ${JNI_INCLUDE_DIRS})
  target_link_libraries(BattleCore PRIVATE pthread)
endif()
