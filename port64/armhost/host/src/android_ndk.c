// armhost - the Android NDK surface the guest uses: ANativeWindow_*, AAsset*,
// AInput*, ASensor*.
//
// These matter more than they look. Unity turns the Java Surface into an
// ANativeWindow with ANativeWindow_fromSurface() and passes that to EGL, so
// without this layer nativeRecreateGfxState has no window and nothing renders.
// Handles cross the boundary through the same table the EGL code uses.

#include "hostlibc.h"

#include <jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <stdint.h>
#include <string.h>

#include "alog.h"

#define TAG "armndk"
// Round 141: logcat and the pullable file get the same record (alog.c).
#define LOGI(...) armhost_log(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) armhost_log(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#define A (armhost_cpu)
#define A0 (A->arg[0])
#define A1 (A->arg[1])
#define A2 (A->arg[2])
#define A3 (A->arg[3])

uint32_t armhost_to_guest(void *p);
void *armhost_from_guest(uint32_t g);
jobject jnibridge_ref_from_guest(uint32_t h);
JNIEnv *jnibridge_env(void);

static struct {
    int loaded;
    void *(*ANativeWindow_fromSurface)(void *, void *);
    void (*ANativeWindow_acquire)(void *);
    void (*ANativeWindow_release)(void *);
    int32_t (*ANativeWindow_getWidth)(void *);
    int32_t (*ANativeWindow_getHeight)(void *);
    int32_t (*ANativeWindow_setBuffersGeometry)(void *, int32_t, int32_t, int32_t);
    void *(*AAssetManager_fromJava)(void *, void *);
    void *(*AAssetManager_open)(void *, const char *, int);
    int (*AAsset_read)(void *, void *, size_t);
    int (*AAsset_close)(void *);
    long (*AAsset_seek)(void *, long, int);
    long (*AAsset_getLength)(void *);
    long (*AAsset_getRemainingLength)(void *);
} ndk;

static void load(void) {
    if (ndk.loaded) return;
    void *h = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (!h) { LOGE("cannot open libandroid.so: %s", dlerror()); return; }
#define R(field, name) *(void **)(&ndk.field) = dlsym(h, name)
    R(ANativeWindow_fromSurface, "ANativeWindow_fromSurface");
    R(ANativeWindow_acquire, "ANativeWindow_acquire");
    R(ANativeWindow_release, "ANativeWindow_release");
    R(ANativeWindow_getWidth, "ANativeWindow_getWidth");
    R(ANativeWindow_getHeight, "ANativeWindow_getHeight");
    R(ANativeWindow_setBuffersGeometry, "ANativeWindow_setBuffersGeometry");
    R(AAssetManager_fromJava, "AAssetManager_fromJava");
    R(AAssetManager_open, "AAssetManager_open");
    R(AAsset_read, "AAsset_read");
    R(AAsset_close, "AAsset_close");
    R(AAsset_seek, "AAsset_seek");
    R(AAsset_getLength, "AAsset_getLength");
    R(AAsset_getRemainingLength, "AAsset_getRemainingLength");
#undef R
    ndk.loaded = 1;
    LOGI("libandroid resolved");
}

// --- ANativeWindow --------------------------------------------------------

static uint32_t h_fromSurface(emu *e) {
    (void)e;
    load();
    jobject surface = jnibridge_ref_from_guest(A1);
    JNIEnv *env = jnibridge_env();
    if (!ndk.ANativeWindow_fromSurface || !surface || !env) {
        LOGE("ANativeWindow_fromSurface: surface=%p env=%p", (void *)surface, (void *)env);
        return 0;
    }
    void *w = ndk.ANativeWindow_fromSurface(env, surface);
    LOGI("ANativeWindow_fromSurface -> %p", w);
    return armhost_to_guest(w);
}

static uint32_t h_acquire(emu *e) {
    (void)e;
    load();
    if (ndk.ANativeWindow_acquire) ndk.ANativeWindow_acquire(armhost_from_guest(A0));
    return 0;
}
static uint32_t h_release(emu *e) {
    (void)e;
    load();
    if (ndk.ANativeWindow_release) ndk.ANativeWindow_release(armhost_from_guest(A0));
    return 0;
}
static uint32_t h_width(emu *e) {
    (void)e;
    load();
    int32_t w = ndk.ANativeWindow_getWidth ? ndk.ANativeWindow_getWidth(armhost_from_guest(A0)) : 0;
    // Round 145: the window size Unity sees is the size it will render at. A
    // zero here would make every later present an empty buffer.
    static int logged;
    if (logged < 4) { logged++; LOGI("ANativeWindow_getWidth(%#x) -> %d", A0, (int)w); }
    return (uint32_t)w;
}
static uint32_t h_height(emu *e) {
    (void)e;
    load();
    int32_t h = ndk.ANativeWindow_getHeight ? ndk.ANativeWindow_getHeight(armhost_from_guest(A0)) : 0;
    static int logged;
    if (logged < 4) { logged++; LOGI("ANativeWindow_getHeight(%#x) -> %d", A0, (int)h); }
    return (uint32_t)h;
}
static uint32_t h_geometry(emu *e) {
    (void)e;
    load();
    uint32_t r = ndk.ANativeWindow_setBuffersGeometry
               ? (uint32_t)ndk.ANativeWindow_setBuffersGeometry(
                     armhost_from_guest(A0), (int32_t)A1, (int32_t)A2, (int32_t)A3)
               : 0;
    static int logged;
    if (logged < 4) {
        logged++;
        LOGI("ANativeWindow_setBuffersGeometry(%#x, w=%d, h=%d, fmt=%d) -> %d",
             A0, (int)A1, (int)A2, (int)A3, (int)r);
    }
    return r;
}

// --- AAssetManager --------------------------------------------------------

static uint32_t h_assetManagerFromJava(emu *e) {
    (void)e;
    load();
    jobject mgr = jnibridge_ref_from_guest(A1);
    JNIEnv *env = jnibridge_env();
    if (!ndk.AAssetManager_fromJava || !mgr || !env) return 0;
    void *m = ndk.AAssetManager_fromJava(env, mgr);
    LOGI("AAssetManager_fromJava(%p) -> %p", (void *)mgr, m);
    return armhost_to_guest(m);
}
static uint32_t h_assetOpen(emu *e) {
    (void)e;
    load();
    void *mgr = armhost_from_guest(A0);
    const char *name = (const char *)(uintptr_t)A1;
    if (!mgr || !name) return 0;
    void *a = ndk.AAssetManager_open ? ndk.AAssetManager_open(mgr, name, (int)A2) : 0;
    if (!a) LOGI("AAssetManager_open(\"%s\") -> null", name);
    else LOGE("AAssetManager_open(\"%s\", mode %d) -> %p", name, (int)A2, a);
    return armhost_to_guest(a);
}
static uint32_t h_assetRead(emu *e) {
    (void)e;
    load();
    void *a = armhost_from_guest(A0);
    uint32_t n = (ndk.AAsset_read && a)
                     ? (uint32_t)ndk.AAsset_read(a, (void *)(uintptr_t)A1, A2) : 0;
    // What the guest actually receives from the APK matters: Mono reports an
    // "invalid CIL image" when the bytes it is handed are short or empty, and the
    // only way to tell a short read from a bad offset is to log both sides.
    if (e->trace)
        LOGE("AAsset_read(%p, buf=%#x, want=%u) -> %u", a, A1, A2, n);
    return n;
}
static uint32_t h_assetClose(emu *e) {
    (void)e;
    load();
    void *a = armhost_from_guest(A0);
    return (ndk.AAsset_close && a) ? (uint32_t)ndk.AAsset_close(a) : 0;
}
static uint32_t h_assetSeek(emu *e) {
    (void)e;
    load();
    void *a = armhost_from_guest(A0);
    return (ndk.AAsset_seek && a) ? (uint32_t)ndk.AAsset_seek(a, (long)(int32_t)A1, (int)A2) : 0;
}
static uint32_t h_assetLength(emu *e) {
    (void)e;
    load();
    void *a = armhost_from_guest(A0);
    uint32_t n = (ndk.AAsset_getLength && a) ? (uint32_t)ndk.AAsset_getLength(a) : 0;
    if (e->trace) LOGE("AAsset_getLength(%p) -> %u", a, n);
    return n;
}
static uint32_t h_assetRemaining(emu *e) {
    (void)e;
    load();
    void *a = armhost_from_guest(A0);
    return (ndk.AAsset_getRemainingLength && a) ? (uint32_t)ndk.AAsset_getRemainingLength(a) : 0;
}

// --- sensors and input: harmless no-ops until something needs them --------

static uint32_t h_zero(emu *e) { (void)e; return 0; }

static const struct { const char *name; host_fn fn; } kBindings[] = {
    {"ANativeWindow_fromSurface", h_fromSurface},
    {"ANativeWindow_acquire", h_acquire},
    {"ANativeWindow_release", h_release},
    {"ANativeWindow_getWidth", h_width},
    {"ANativeWindow_getHeight", h_height},
    {"ANativeWindow_setBuffersGeometry", h_geometry},
    {"AAssetManager_fromJava", h_assetManagerFromJava},
    {"AAssetManager_open", h_assetOpen},
    {"AAsset_read", h_assetRead},
    {"AAsset_close", h_assetClose},
    {"AAsset_seek", h_assetSeek},
    {"AAsset_getLength", h_assetLength},
    {"AAsset_getRemainingLength", h_assetRemaining},

    {"ASensorManager_getInstance", h_zero},
    {"ASensorManager_createEventQueue", h_zero},
    {"ASensorManager_destroyEventQueue", h_zero},
    {"ASensorEventQueue_enableSensor", h_zero},
    {"ASensorEventQueue_disableSensor", h_zero},
    {"ASensorEventQueue_setEventRate", h_zero},
    {"ASensorEventQueue_getEvents", h_zero},
    {"ASensorEventQueue_hasEvents", h_zero},
    {"ALooper_prepare", h_zero},
    {"ALooper_forThread", h_zero},
    {"AInputEvent_getType", h_zero},
    {"AInputEvent_getDeviceId", h_zero},
    {"AKeyEvent_getAction", h_zero},
    {"AKeyEvent_getKeyCode", h_zero},
    {"AKeyEvent_getMetaState", h_zero},
};

host_fn ndk_lookup(const char *name) {
    for (size_t i = 0; i < sizeof kBindings / sizeof kBindings[0]; i++)
        if (!strcmp(kBindings[i].name, name)) return kBindings[i].fn;
    return 0;
}
