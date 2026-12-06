// JNI entry points for the armhost test APK.
//
// Two probes, both run inside the 64-bit app process:
//   nativeRun   - the original 32-bit libBattleCore.so, engine lifecycle
//   nativeUnity - libmain -> NativeLoader.load -> libunity -> JNI_OnLoad
//
// Results are shown on screen and written to logcat under "armhost".

#include <jni.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <android/log.h>

#include "armjni.h"
#include "emu.h"
#include "alog.h"

#define TAG "armhost"

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} sbuf;

// Appends one line to the report and mirrors it to logcat.
static void sb_line(sbuf *s, const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    // Round 141: logcat and the pullable file both get the report line.
    armhost_log(ANDROID_LOG_INFO, TAG, "%s", line);
    int n = snprintf(s->buf + s->len, s->cap - s->len, "%s\n", line);
    if (n > 0) s->len += (size_t)n;
    if (s->len >= s->cap) s->len = s->cap - 1;
}

static uint32_t f32bits(float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

static uint32_t guest_string(emu *e, const char *s) {
    size_t n = strlen(s) + 1;
    uint32_t p = emu_alloc(e, (uint32_t)n);
    if (p) memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

JNIEXPORT jstring JNICALL
Java_com_ash_armhost_MainActivity_nativeRun(JNIEnv *env, jclass cls,
                                            jstring libPath) {
    (void)cls;
    static char text[4096];
    sbuf s = { text, sizeof text, 0 };
    const char *path = (*env)->GetStringUTFChars(env, libPath, 0);

    sb_line(&s, "armhost: 64-bit runtime starting");
    sb_line(&s, "guest library: %s", path ? path : "(null)");

    emu e;
    if (emu_init(&e, 0) != 0) {
        sb_line(&s, "emu_init FAILED (could not reserve an arena)");
        goto done;
    }
    sb_line(&s, "arena reserved at %#x (512 MiB), CPU ready", armhost_arena_base);

    uint32_t base = emu_load(&e, path);
    if (!base) {
        sb_line(&s, "emu_load FAILED");
        emu_fini(&e);
        goto done;
    }
    sb_line(&s, "loaded at %#x: %u thunks", base, e.thunks.count);

    emu_run_ctors(&e, &e.mods[e.nmods - 1]);
    sb_line(&s, "constructors done%s", e.main_cpu.stop ? " (STOPPED)" : "");

    uint32_t create = emu_sym(&e, "BattleCoreEngineCreate");
    uint32_t exist = emu_sym(&e, "BattleCoreEngineIsExist");
    uint32_t tick = emu_sym(&e, "BattleCoreEngineTick");
    uint32_t del = emu_sym(&e, "BattleCoreEngineDelete");

    uint32_t obj = create ? emu_call(&e, create, 0, 0) : 0;
    sb_line(&s, "Create -> %#x, IsExist -> %u", obj,
            exist ? emu_call(&e, exist, 0, 0) : 0);

    if (tick) {
        uint32_t args[2] = { f32bits(1.0f / 60.0f), 1 };
        int ok = 0;
        for (int i = 0; i < 120; i++) {
            if (emu_call(&e, tick, args, 2) == 1) ok++;
            if (e.main_cpu.stop) break;
        }
        sb_line(&s, "Tick: %d/120 frames returned 1", ok);
        sb_line(&s, ok == 120 ? "RESULT: engine lifecycle OK"
                              : "RESULT: engine lifecycle FAILED");
    }

    if (del) {
        // BattleCoreEngineDelete crashes inside libhoudini on this host (the ARM
        // translator BlueStacks ships), while it is clean on WSL, so the probe
        // skips it to keep the app alive.
        (void)del;
        sb_line(&s, "shutdown: Delete skipped (crashes libhoudini)");
    }

    // Decisive experiment: a second uc_engine sharing the arena, running one
    // trivial guest call. Nothing else here differs from the run above.
    if (exist) {
        uint32_t r2 = emu_call_on_temp_cpu(&e, exist, 0, 0);
        sb_line(&s, "second engine: IsExist -> %u", r2);
    }
    emu_fini(&e);

done:
    if (path) (*env)->ReleaseStringUTFChars(env, libPath, path);
    return (*env)->NewStringUTF(env, text);
}

// Java -> guest: the reverse direction of every call so far. A Java native
// method here, running on an ART thread, invokes 32-bit ARM code inside the
// emulator. This is the seam that UnityPlayer's Java side will use.
static emu g_proxy;
static int g_proxy_ready;
static uint32_t g_proxy_probe;

JNIEXPORT jint JNICALL
Java_com_ash_armhost_MainActivity_guestProbe(JNIEnv *env, jclass cls,
                                            jstring libDir) {
    (void)cls;
    const char *dir = (*env)->GetStringUTFChars(env, libDir, 0);
    if (!g_proxy_ready) {
        if (emu_init(&g_proxy, 0) != 0) {
            if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
            return -1;
        }
        char path[400];
        snprintf(path, sizeof path, "%s/libegltest.so", dir);
        if (!emu_load(&g_proxy, path)) {
            if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
            return -2;
        }
        emu_run_ctors(&g_proxy, &g_proxy.mods[g_proxy.nmods - 1]);
        g_proxy_probe = emu_sym(&g_proxy, "guest_egl_probe");
        g_proxy_ready = 1;
    }
    if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
    if (!g_proxy_probe) return -3;

    // Called from an ART thread rather than our own, so it needs its own CPU.
    uint32_t r = emu_call_on_temp_cpu(&g_proxy, g_proxy_probe, 0, 0);
    armhost_log(ANDROID_LOG_INFO, TAG,
                "java->guest: guest_egl_probe returned %u", r);
    return (jint)r;
}

// Binds the guest's Unity natives onto the game's own classes, using the real
// JNIEnv that loaded this library.
void jnibridge_bind(emu *e, JNIEnv *env, jclass unityPlayer, const char *libdir);
void jnibridge_set_loader(JNIEnv *env, jobject loader);

JNIEXPORT void JNICALL
Java_com_ash_armhost_ProxyActivity_nativeSetLoader(JNIEnv *env, jclass cls,
                                                   jobject loader) {
    (void)cls;
    jnibridge_set_loader(env, loader);
}

void jnibridge_bind_loader(JNIEnv *env, jclass nativeLoader);

// Round 141: file logging for a phone with no root. Java passes the real
// app-specific paths (getExternalFilesDir / getFilesDir), so neither is
// hardcoded; alog.c's literal fallback only covers a call that never happens.
JNIEXPORT void JNICALL
Java_com_ash_armhost_ProxyActivity_nativeSetLogPath(JNIEnv *env, jclass cls,
                                                    jstring path) {
    (void)cls;
    if (!path) return;
    const char *p = (*env)->GetStringUTFChars(env, path, 0);
    if (p) {
        armhost_log_set_path(p);
        (*env)->ReleaseStringUTFChars(env, path, p);
    }
}

JNIEXPORT void JNICALL
Java_com_ash_armhost_ProxyActivity_nativeSetLogPathInternal(JNIEnv *env, jclass cls,
                                                            jstring path) {
    (void)cls;
    if (!path) return;
    const char *p = (*env)->GetStringUTFChars(env, path, 0);
    if (p) {
        armhost_log_set_internal_path(p);
        (*env)->ReleaseStringUTFChars(env, path, p);
    }
}

// The activity's own Log.i lines (resume/surface/focus/alive/report) go through
// here as well, so the file alone tells the whole story of a phone run.
JNIEXPORT void JNICALL
Java_com_ash_armhost_ProxyActivity_nativeLog(JNIEnv *env, jclass cls, jstring jtag,
                                             jstring jtext) {
    (void)cls;
    const char *tag = jtag ? (*env)->GetStringUTFChars(env, jtag, 0) : 0;
    const char *text = jtext ? (*env)->GetStringUTFChars(env, jtext, 0) : 0;
    armhost_log(ANDROID_LOG_INFO, tag ? tag : "armhost", "%s", text ? text : "");
    if (tag) (*env)->ReleaseStringUTFChars(env, jtag, tag);
    if (text) (*env)->ReleaseStringUTFChars(env, jtext, text);
}

JNIEXPORT jint JNICALL
Java_com_ash_armhost_ProxyActivity_nativeBind(JNIEnv *env, jclass cls,
                                             jclass unityPlayer, jclass nativeLoader,
                                             jstring libDir) {
    (void)cls;
    const char *dir = (*env)->GetStringUTFChars(env, libDir, 0);
    if (!g_proxy_ready) {
        // Per-call tracing produces thousands of lines a second, which pushes
        // the interesting lines out of logcat. It is opt-in: `setprop
        // armhost.trace 1` before starting the activity.
        char trace_prop[128];
        int trace = __system_property_get("armhost.trace", trace_prop) > 0 &&
                    trace_prop[0] == '1';
        extern int g_trace;
        g_trace = trace;
        if (emu_init(&g_proxy, trace) != 0) {
            if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
            return -1;
        }
        // Without this the guest's dlopen("<name>") has nowhere to look: the
        // engine opens libmono by bare name, fails, shows its error dialog and
        // never creates a GfxDevice (so no EGL, no GL, no frame).
        if (dir) emu_set_libdir(&g_proxy, dir);
        char path[400];
        snprintf(path, sizeof path, "%s/libmain.so", dir);
        if (!emu_load(&g_proxy, path)) {
            if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
            return -2;
        }
        emu_run_ctors(&g_proxy, &g_proxy.mods[g_proxy.nmods - 1]);
        int m_main = g_proxy.nmods - 1;
        snprintf(path, sizeof path, "%s/libunity.so", dir);
        if (!emu_load(&g_proxy, path)) {
            if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
            return -3;
        }
        emu_run_ctors(&g_proxy, &g_proxy.mods[g_proxy.nmods - 1]);

        uint32_t vmp = arm_jni_vm(&g_proxy);
        arm_jni_env(&g_proxy);   // builds the JavaVM/JNIEnv tables the guest reads
        uint32_t onload = emu_sym_module(&g_proxy, m_main, "JNI_OnLoad");
        if (onload) { uint32_t a[2] = { vmp, 0 }; emu_call(&g_proxy, onload, a, 2); }
        uint32_t u = emu_sym_module(&g_proxy, g_proxy.nmods - 1, "JNI_OnLoad");
        if (u) { uint32_t a[2] = { vmp, 0 }; emu_call(&g_proxy, u, a, 2); }
        g_proxy_ready = 1;
    }
    if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
    jnibridge_bind(&g_proxy, env, unityPlayer, dir);
    if (nativeLoader) jnibridge_bind_loader(env, nativeLoader);
    return 1;
}

JNIEXPORT jstring JNICALL
Java_com_ash_armhost_UnityActivity_nativeEgl(JNIEnv *env, jclass cls,
                                             jstring libDir) {
    (void)cls;
    static char text[2048];
    sbuf s = { text, sizeof text, 0 };
    const char *dir = (*env)->GetStringUTFChars(env, libDir, 0);
    char path[400];

    sb_line(&s, "egl: guest probe starting");
    emu e;
    if (emu_init(&e, 0) != 0) {
        sb_line(&s, "egl: emu_init FAILED");
        goto done;
    }
    snprintf(path, sizeof path, "%s/libegltest.so", dir);
    if (!emu_load(&e, path)) {
        sb_line(&s, "egl: cannot load libegltest.so");
        emu_fini(&e);
        goto done;
    }
    emu_run_ctors(&e, &e.mods[e.nmods - 1]);

    uint32_t probe = emu_sym(&e, "guest_egl_probe");
    if (!probe) {
        sb_line(&s, "egl: probe symbol missing");
        emu_fini(&e);
        goto done;
    }
    uint32_t ok = emu_call(&e, probe, 0, 0);
    sb_line(&s, "egl: probe -> %u%s", ok,
            e.main_cpu.stop ? " (cpu stopped)" : "");
    if (!ok) {
        uint32_t err = emu_call(&e, emu_sym(&e, "guest_egl_error"), 0, 0);
        sb_line(&s, "egl: error %#x", err);
    } else {
        uint32_t vend = emu_call(&e, emu_sym(&e, "guest_egl_vendor"), 0, 0);
        uint32_t vers = emu_call(&e, emu_sym(&e, "guest_egl_version"), 0, 0);
        sb_line(&s, "egl: vendor  \"%s\"", vend ? (const char *)(uintptr_t)vend : "?");
        sb_line(&s, "egl: version \"%s\"", vers ? (const char *)(uintptr_t)vers : "?");
    }
    emu_fini(&e);

done:
    if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
    return (*env)->NewStringUTF(env, text);
}

JNIEXPORT jstring JNICALL
Java_com_ash_armhost_UnityActivity_nativeUnity(JNIEnv *env, jclass cls,
                                              jstring libDir) {
    (void)cls;
    static char text[4096];
    sbuf s = { text, sizeof text, 0 };
    const char *dir = (*env)->GetStringUTFChars(env, libDir, 0);
    char path[400];

    sb_line(&s, "unity: bootstrap starting");

    emu e;
    if (emu_init(&e, 0) != 0) {
        sb_line(&s, "unity: emu_init FAILED");
        goto done;
    }
    emu_set_libdir(&e, dir);
    sb_line(&s, "unity: arena %#x", armhost_arena_base);

    snprintf(path, sizeof path, "%s/libmain.so", dir);
    if (!emu_load(&e, path)) {
        sb_line(&s, "unity: cannot load libmain.so");
        emu_fini(&e);
        goto done;
    }
    int m_main = e.nmods - 1;
    sb_line(&s, "libmain at %#x (%u thunks)", e.mods[m_main].base,
            e.thunks.count);
    emu_run_ctors(&e, &e.mods[m_main]);
    sb_line(&s, "libmain constructors done");
    if (e.main_cpu.stop) {
        sb_line(&s, "unity: libmain crashed");
        emu_fini(&e);
        goto done;
    }

    uint32_t envp = arm_jni_env(&e);
    uint32_t vmp = arm_jni_vm(&e);
    sb_line(&s, "JNIEnv %#x JavaVM %#x", envp, vmp);

    uint32_t onload = emu_sym_module(&e, m_main, "JNI_OnLoad");
    if (onload) {
        uint32_t a[2] = { vmp, 0 };
        sb_line(&s, "libmain JNI_OnLoad -> %#x", emu_call(&e, onload, a, 2));
    }

    uint32_t load = arm_jni_find_native("load");
    if (!load) {
        sb_line(&s, "unity: NativeLoader.load not registered");
        emu_fini(&e);
        goto done;
    }
    // Preload libunity ourselves rather than letting libmain's loader do it:
    // a dlopen from inside a thunk needs a second CPU and that path is what
    // faults on this host. Loading it here runs on the main CPU throughout.
    snprintf(path, sizeof path, "%s/libunity.so", dir);
    if (!emu_load(&e, path)) {
        sb_line(&s, "unity: cannot preload libunity.so");
        emu_fini(&e);
        goto done;
    }
    sb_line(&s, "libunity preloaded at %#x", e.mods[e.nmods - 1].base);
    emu_run_ctors(&e, &e.mods[e.nmods - 1]);
    sb_line(&s, "libunity constructors done%s",
            e.main_cpu.stop ? " (STOPPED)" : "");
    if (e.main_cpu.stop) {
        emu_fini(&e);
        goto done;
    }

    if (e.nmods > 1) {
        uint32_t u = emu_sym_module(&e, e.nmods - 1, "JNI_OnLoad");
        if (u) {
            uint32_t a[2] = { vmp, 0 };
            sb_line(&s, "libunity JNI_OnLoad -> %#x", emu_call(&e, u, a, 2));
        }
        jni_stats *st = arm_jni_stats();
        sb_line(&s, "JNI %d FindClass, %d RegisterNatives, %d unknown",
                st->find_class_calls, st->register_natives_calls,
                st->other_calls);
    }
    sb_line(&s, "UNITY RESULT: bootstrap reached the end");
    emu_fini(&e);

done:
    if (dir) (*env)->ReleaseStringUTFChars(env, libDir, dir);
    return (*env)->NewStringUTF(env, text);
}
