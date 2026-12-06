/* Hand-written version of what the shim generator will emit: the 64-bit
 * "libBattleCore.so" that Java loads, forwarding into the ARM32 original. */
#include "../arm32emu.h"
#include "../jni_bridge.h"
#include <stdio.h>
#include <string.h>

static arm32emu *E;

static uint64_t enter(JNIEnv *env, const char *sym, gaddr fn, const uint32_t *args, int n) {
    bcb_begin_call(env);
    uint64_t r = arm32emu_call(E, fn ? fn : arm32emu_sym(E, sym), args, n);
    if (arm32emu_error(E)[0]) fprintf(stderr, "guest error in %s: %s\n", sym, arm32emu_error(E));
    bcb_end_call();
    return r;
}

JNIEXPORT jint JNICALL Java_com_ext_networkplugin_NetworkManager_bridgeInit(JNIEnv *env, jclass cls, jstring path) {
    char err[256];
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    E = arm32emu_new(err, sizeof err);
    int r = arm32emu_add_lib_file(E, p);
    (*env)->ReleaseStringUTFChars(env, path, p);
    if (r) { fprintf(stderr, "load: %s\n", arm32emu_error(E)); return -1; }
    arm32emu_set_jni(E, bcb_jni, NULL);
    if (arm32emu_init(E)) return -2;
    uint32_t a[2] = { arm32emu_guest_vm(E), 0 };
    enter(env, "JNI_OnLoad", 0, a, 2);
    enter(env, "BC_Register", 0, NULL, 0);
    return 0;
}

JNIEXPORT jint JNICALL Java_com_ext_networkplugin_NetworkManager_sumBytes(JNIEnv *env, jclass cls, jbyteArray b) {
    bcb_begin_call(env);
    uint32_t a[3] = { arm32emu_guest_env(E), bcb_wrap_local(cls), bcb_wrap_local(b) };
    jint r = (jint)enter(env, "Java_com_ext_networkplugin_NetworkManager_sumBytes", 0, a, 3);
    bcb_end_call();
    return r;
}

JNIEXPORT jint JNICALL Java_com_ext_networkplugin_NetworkManager_nativeTick(JNIEnv *env, jclass cls, jint x) {
    const bcb_native *n = bcb_find_native("com.ext.networkplugin.NetworkManager", "nativeTick", "(I)I");
    if (!n) { fprintf(stderr, "nativeTick not registered\n"); return -1; }
    bcb_begin_call(env);
    uint32_t a[3] = { arm32emu_guest_env(E), bcb_wrap_local(cls), (uint32_t)x };
    jint r = (jint)enter(env, "nativeTick", n->fn, a, 3);
    bcb_end_call();
    return r;
}
