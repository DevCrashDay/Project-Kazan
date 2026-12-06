// Stub libmain.so for the proxy.
//
// UnityPlayer's static initialiser calls System.loadLibrary("main") and the real
// 32-bit libmain cannot satisfy that on a 64-bit device. This stub loads, reports
// a JNI version, and does nothing else: the actual native methods are registered
// onto the game's classes by libarmhost, and dispatch into the emulator.

#include <jni.h>

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)vm;
    (void)reserved;
    return JNI_VERSION_1_6;
}
