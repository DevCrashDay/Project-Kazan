// libcri_ware_unity.so (arm64-v8a) - runs the game's original 32-bit CRI library in
// the armhost emulator (port64/armhost/host). Generated from the 38 functions the game
// actually calls (traced with port64/scripts/cri_stub's call logging, test22).
//
// Marshaling notes:
//  * handles/pointers returned by CRI are guest addresses; C# keeps them in IntPtr and
//    passes them back, so 32<->64 bit casts are lossless here.
//  * strings are copied into guest memory for the call and freed afterwards (CRI copies
//    the name/path it needs).
//  * the Unity-facing config structs are pointer-free (ints/floats), so a byte copy is
//    the correct translation; the vector is three floats.
//  * CueInfo is the one layout that differs: the guest writes 32-bit name/userData
//    pointers, while the C# parser on a 64-bit runtime reads 8-byte pointers at offsets
//    8 and 16. This shim rebuilds that 64-bit layout with copies of the strings.

#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/system_properties.h>

#include "emu.h"

#define TAG "port64cri"
#define LOGI(...) __android_log_print(3, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(6, TAG, __VA_ARGS__)
#include <android/log.h>

extern void jnibridge_set_loader(JNIEnv *env, jobject loader);

// The original 32-bit library, embedded by build-shim.sh (objcopy -I binary).
extern const unsigned char _binary_cri_arm32_bin_start[];
extern const unsigned char _binary_cri_arm32_bin_end[];

static emu G;
static int g_state;                 // 0 = not tried, 1 = ready, -1 = failed
static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
static JavaVM *g_vm;

// Unity's DllImport is a plain dlopen, which does not call JNI_OnLoad, and
// JNI_GetCreatedJavaVMs is not available to app libraries. The APK therefore
// loads this library from Java (UnityPlayerActivity's static initializer), which
// gives us the VM here; the emulator itself still starts lazily on the first call.
JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_vm = vm;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK && env)
        jnibridge_set_loader(env, NULL);
    LOGI("JNI_OnLoad: vm=%p env=%p", (void *)vm, (void *)env);
    return JNI_VERSION_1_6;
}

static void mkdir_p(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
}

static int extract_lib(char *out, size_t outlen) {
    char pkg[200] = { 0 };
    FILE *f = fopen("/proc/self/cmdline", "rb");
    if (!f) return 0;
    size_t n = fread(pkg, 1, sizeof pkg - 1, f);
    fclose(f);
    if (!n) return 0;
    pkg[n] = 0;
    if (strchr(pkg, ':')) *strchr(pkg, ':') = 0;    // strip ":unity" style suffixes

    char dir[400];
    snprintf(dir, sizeof dir, "/data/user/0/%s/files/port64", pkg);
    mkdir_p(dir);
    snprintf(out, outlen, "%s/libcri_arm32.so", dir);

    const size_t want = (size_t)(_binary_cri_arm32_bin_end - _binary_cri_arm32_bin_start);
    FILE *chk = fopen(out, "rb");
    if (chk) {
        fseek(chk, 0, SEEK_END);
        long have = ftell(chk);
        fclose(chk);
        if ((size_t)have == want) return 1;
    }
    FILE *o = fopen(out, "wb");
    if (!o) { LOGE("cannot write %s", out); return 0; }
    size_t w = fwrite(_binary_cri_arm32_bin_start, 1, want, o);
    fclose(o);
    if (w != want) { LOGE("short write %zu/%zu", w, want); return 0; }
    chmod(out, 0755);
    LOGI("extracted arm32 lib: %s (%zu bytes)", out, want);
    return 1;
}

static int ensure(void) {
    if (g_state) return g_state > 0;
    pthread_mutex_lock(&g_init_lock);
    if (!g_state) {
        if (g_vm) {
            JNIEnv *env = NULL;
            if ((*g_vm)->AttachCurrentThread(g_vm, (void **)&env, NULL) == JNI_OK && env)
                jnibridge_set_loader(env, NULL);
        } else {
            LOGE("no JavaVM (library was not loaded from Java)");
        }
        char path[512];
        if (extract_lib(path, sizeof path) && emu_init(&G, 0) == 0) {
            uint32_t base = emu_load(&G, path);
            if (base) {
                extern void crihle_install(emu *e, uint32_t base);
                crihle_install(&G, base);
                emu_run_ctors(&G, &G.mods[G.nmods - 1]);
                g_state = 1;
                LOGI("CRI guest ready: base=%#x thunks=%u fds=%d", base, G.thunks.count, G.nmods);
            } else {
                LOGE("emu_load failed for %s", path);
            }
        }
        if (!g_state) g_state = -1;
    }
    pthread_mutex_unlock(&g_init_lock);
    return g_state > 0;
}

static uint32_t gtmp(const void *src, uint32_t n) {
    uint32_t p = emu_alloc(&G, n ? n : 1);
    if (p) {
        if (src) memcpy((void *)(uintptr_t)p, src, n);
        else memset((void *)(uintptr_t)p, 0, n);
    }
    return p;
}
static uint32_t gstr(const char *s) {
    if (!s) return 0;
    return gtmp(s, (uint32_t)strlen(s) + 1);
}
static void gfree(uint32_t p) { if (p) emu_free(&G, p); }

// emu_sym is a linear strcmp scan over the whole symbol table; the game makes dozens of CRI
// calls per frame, so cache the result. Every caller passes a string literal, so the name
// pointer is a stable key.
#define SYMCACHE_SLOTS 1024
static struct { const char *name; uint32_t fn; } g_symcache[SYMCACHE_SLOTS];
static pthread_mutex_t g_symcache_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t sym_cached(const char *name) {
    uint32_t h = (uint32_t)(((uintptr_t)name >> 3) * 2654435761u) & (SYMCACHE_SLOTS - 1);
    // lock-free lookup: a slot's fn is written before its name is published (release/acquire)
    uint32_t i = h;
    for (int n = 0; n < 32; n++, i = (i + 1) & (SYMCACHE_SLOTS - 1)) {
        const char *k = __atomic_load_n(&g_symcache[i].name, __ATOMIC_ACQUIRE);
        if (k == name) return g_symcache[i].fn;
        if (!k) break;
    }
    uint32_t fn = emu_sym(&G, name);
    if (!fn) return 0;
    pthread_mutex_lock(&g_symcache_lock);
    i = h;
    for (int n = 0; n < 32; n++, i = (i + 1) & (SYMCACHE_SLOTS - 1)) {
        const char *k = g_symcache[i].name;
        if (k == name) break;  // another thread inserted it
        if (!k) {
            g_symcache[i].fn = fn;
            __atomic_store_n(&g_symcache[i].name, name, __ATOMIC_RELEASE);
            break;
        }
    }
    pthread_mutex_unlock(&g_symcache_lock);
    return fn;
}

// --- API call profile: how long the game's CRI calls block (logged every 5 s) ---
#define PROF_SLOTS 256
static struct { const char *name; uint64_t ns; uint32_t calls; } g_prof[PROF_SLOTS];
static uint64_t g_prof_t0, g_prof_ns, g_prof_max;
static uint32_t g_prof_calls;
static pthread_mutex_t g_prof_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void prof_add(const char *name, uint64_t dt, uint64_t t1) {
    pthread_mutex_lock(&g_prof_lock);
    g_prof_calls++; g_prof_ns += dt; if (dt > g_prof_max) g_prof_max = dt;
    uint32_t i = (uint32_t)(((uintptr_t)name >> 3) * 2654435761u) & (PROF_SLOTS - 1);
    for (int n = 0; n < PROF_SLOTS; n++, i = (i + 1) & (PROF_SLOTS - 1))
        if (!g_prof[i].name || g_prof[i].name == name) { g_prof[i].name = name; g_prof[i].ns += dt; g_prof[i].calls++; break; }
    if (!g_prof_t0) g_prof_t0 = t1;
    if (t1 - g_prof_t0 >= 5000000000ull) {
        char top[640]; int off = 0;
        for (int k = 0; k < 6; k++) {
            int best = -1;
            for (int j = 0; j < PROF_SLOTS; j++)
                if (g_prof[j].name && g_prof[j].calls && (best < 0 || g_prof[j].ns > g_prof[best].ns)) best = j;
            if (best < 0) break;
            off += snprintf(top + off, sizeof top - off, " %s=%ums/%u", g_prof[best].name + 0,
                            (unsigned)(g_prof[best].ns / 1000000), g_prof[best].calls);
            g_prof[best].calls = 0; g_prof[best].ns = 0;
            if (off >= (int)sizeof top - 80) break;
        }
        LOGI("api profile 5s: %u calls, %u ms blocked, max %u ms |%s", g_prof_calls,
             (unsigned)(g_prof_ns / 1000000), (unsigned)(g_prof_max / 1000000), top);
        for (int j = 0; j < PROF_SLOTS; j++) { g_prof[j].calls = 0; g_prof[j].ns = 0; }
        g_prof_calls = 0; g_prof_ns = 0; g_prof_max = 0; g_prof_t0 = t1;
    }
    pthread_mutex_unlock(&g_prof_lock);
}

static uint32_t gcall_raw(const char *name, const uint32_t *args, int nargs);

// --- async queue for void API calls --------------------------------------------
// Every guest call needs the emulator's global exec lock, which the emulated CRI threads
// (server, decoders, OpenSL sink) hold for long stretches. The game makes ~12 void CRI calls
// per frame (3D listener/source updates, volumes); waiting for the lock on each cost ~36% of
// the main thread. Void calls are queued and run in order on one worker thread; any call that
// returns a value first drains the queue, so the guest sees the same call order as before.
#define Q_SLOTS 4096
typedef struct { const char *name; uint32_t args[20]; int n; uint32_t tofree[2]; } qcmd;
static qcmd g_q[Q_SLOTS];
static uint32_t g_qhead, g_qtail;  // head = next to run, tail = next free
static int g_qbusy;
static pthread_mutex_t g_qlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_qcv = PTHREAD_COND_INITIALIZER;     // work available
static pthread_cond_t g_qidle = PTHREAD_COND_INITIALIZER;   // queue drained
static pthread_once_t g_qonce = PTHREAD_ONCE_INIT;
static __thread int t_is_qworker;

static void *qworker(void *arg) {
    (void)arg;
    t_is_qworker = 1;
    if (g_vm) { JNIEnv *env = NULL; (*g_vm)->AttachCurrentThread(g_vm, (void **)&env, NULL); }
    pthread_mutex_lock(&g_qlock);
    for (;;) {
        while (g_qhead == g_qtail) { g_qbusy = 0; pthread_cond_broadcast(&g_qidle); pthread_cond_wait(&g_qcv, &g_qlock); }
        qcmd c = g_q[g_qhead % Q_SLOTS];
        g_qbusy = 1;
        pthread_mutex_unlock(&g_qlock);
        gcall_raw(c.name, c.args, c.n);
        if (c.tofree[0]) gfree(c.tofree[0]);
        if (c.tofree[1]) gfree(c.tofree[1]);
        pthread_mutex_lock(&g_qlock);
        g_qhead++;
    }
    return NULL;
}
static void qstart(void) { pthread_t t; pthread_create(&t, NULL, qworker, NULL); pthread_detach(t); }
static void qdrain(void) {
    if (t_is_qworker) return;
    uint64_t t0 = now_ns();
    pthread_mutex_lock(&g_qlock);
    uint32_t depth = g_qtail - g_qhead;
    while (g_qhead != g_qtail || g_qbusy) pthread_cond_wait(&g_qidle, &g_qlock);
    pthread_mutex_unlock(&g_qlock);
    uint64_t dt = now_ns() - t0;
    if (dt > 100000000ull) LOGI("queue drain waited %u ms (depth %u)", (unsigned)(dt / 1000000), depth);
}
static int coalescable(const char *name) {
    return strstr(name, "3dSource_Set") || strstr(name, "3dListener_Set") ||
           strstr(name, "3dSource_Update") || strstr(name, "3dListener_Update") ||
           !strcmp(name, "criAtomExPlayer_SetVolume") || !strcmp(name, "criAtomExPlayer_SetPitch") ||
           !strcmp(name, "criAtomExCategory_SetVolumeByName");
}
// Queue a void call; f0/f1 are guest temporaries to free after it ran.
static void gcall_async(const char *name, const uint32_t *args, int nargs, uint32_t f0, uint32_t f1) {
    if (nargs > 20) { LOGE("gcall_async %s: too many args", name); return; }
    pthread_once(&g_qonce, qstart);
    uint64_t t0 = now_ns();
    pthread_mutex_lock(&g_qlock);
    // Coalesce per-frame state setters: only the newest value per (function, handle) matters,
    // and the worker cannot run ~600 lock-bound calls/s. Replacing the pending entry in place
    // keeps the queue short, so a later synchronous call never waits for a long backlog.
    // (The entry at g_qhead may be executing right now, so it is never replaced.)
    if (coalescable(name)) {
        for (uint32_t i = g_qtail; i - g_qhead > 1; ) {  // i-1 runs tail-1 .. head+1
            i--;
            qcmd *p = &g_q[i % Q_SLOTS];
            if (p->name == name && p->n == nargs && (nargs == 0 || p->args[0] == args[0])) {
                if (p->tofree[0]) gfree(p->tofree[0]);
                if (p->tofree[1]) gfree(p->tofree[1]);
                if (nargs) memcpy(p->args, args, (size_t)nargs * 4);
                p->tofree[0] = f0; p->tofree[1] = f1;
                pthread_mutex_unlock(&g_qlock);
                uint64_t t1 = now_ns();
                prof_add(name, t1 - t0, t1);
                return;
            }
        }
    }
    while (g_qtail - g_qhead >= Q_SLOTS) pthread_cond_wait(&g_qidle, &g_qlock);  // full: back-pressure
    qcmd *c = &g_q[g_qtail % Q_SLOTS];
    c->name = name; c->n = nargs; c->tofree[0] = f0; c->tofree[1] = f1;
    if (nargs) memcpy(c->args, args, (size_t)nargs * 4);
    g_qtail++;
    g_qbusy = 1;
    pthread_cond_signal(&g_qcv);
    pthread_mutex_unlock(&g_qlock);
    uint64_t t1 = now_ns();
    prof_add(name, t1 - t0, t1);
}
__attribute__((visibility("hidden"))) void cri_shim_call_async(const char *name, const uint32_t *args, int nargs) {
    gcall_async(name, args, nargs, 0, 0);
}

static uint32_t gcall(const char *name, const uint32_t *args, int nargs) {
    uint64_t t0 = now_ns();
    qdrain();
    uint32_t r = gcall_raw(name, args, nargs);
    uint64_t t1 = now_ns();
    prof_add(name, t1 - t0, t1);
    return r;
}
static uint32_t gcall_raw(const char *name, const uint32_t *args, int nargs) {
    uint32_t fn = sym_cached(name);
    if (!fn) { LOGE("missing guest export %s", name); return 0; }
    // game-side callers (main thread, queue worker) get the exec lock ahead of CRI's own threads
    static __thread int prio_set;
    if (!prio_set) { prio_set = 1; emu_exec_set_priority(1); }
    static int n;
    if (n < 200) { n++; LOGI("call #%d %s", n, name); }
    return emu_call(&G, fn, args, nargs);
}
static uint32_t fbits(float f) { uint32_t w; memcpy(&w, &f, 4); return w; }

// Ask the guest for its last error string (CRI's error handler fills a buffer).
static void log_cri_error(const char *what) {
    uint32_t fn = emu_sym(&G, "criWareUnity_GetFirstError");
    if (!fn) return;
    uint32_t p = emu_call(&G, fn, NULL, 0);
    if (p) LOGI("%s failed: %s", what, (const char *)(uintptr_t)p);
}
static uint32_t fn32(const char *name) { return emu_sym(&G, name); }

// --- helpers for the generated forwarders in cri_forward.c --------------------
// Strings are interned: CRI may keep a cue/category name pointer, and the set of
// names a game uses is small, so each distinct string gets one permanent guest copy.
#define INTERN_SLOTS 8192
static struct { uint32_t hash; uint32_t g; char *s; } g_intern[INTERN_SLOTS];
static pthread_mutex_t g_intern_lock = PTHREAD_MUTEX_INITIALIZER;
__attribute__((visibility("hidden"))) uint32_t cri_shim_intern(const char *s) {
    if (!s) return 0;
    uint32_t h = 2166136261u;
    for (const char *p = s; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    pthread_mutex_lock(&g_intern_lock);
    uint32_t i = h & (INTERN_SLOTS - 1), g = 0;
    for (int n = 0; n < INTERN_SLOTS; n++, i = (i + 1) & (INTERN_SLOTS - 1)) {
        if (!g_intern[i].s) {
            g = gstr(s);
            g_intern[i].hash = h; g_intern[i].g = g; g_intern[i].s = strdup(s);
            break;
        }
        if (g_intern[i].hash == h && strcmp(g_intern[i].s, s) == 0) { g = g_intern[i].g; break; }
    }
    if (!g) g = gstr(s);  // table full: leak a copy rather than fail
    pthread_mutex_unlock(&g_intern_lock);
    return g;
}
static int ensure(void);
__attribute__((visibility("hidden"))) int cri_shim_ensure(void) { return ensure(); }
__attribute__((visibility("hidden"))) uint32_t cri_shim_call(const char *name, const uint32_t *args, int nargs) {
    return gcall(name, args, nargs);
}

// ---------------------------------------------------------------------------
// the API the game uses
// ---------------------------------------------------------------------------

__attribute__((visibility("default"))) int32_t criWareUnity_GetVersionNumber(void) {
    if (!ensure()) return 0;
    return (int32_t)gcall("criWareUnity_GetVersionNumber", NULL, 0);
}

__attribute__((visibility("default"))) int32_t criWareUnity_SetDecryptionKey(
        uint64_t key, const char *keyName, int32_t b1, int32_t b2) {
    if (!ensure()) return 0;
    uint32_t s = gstr(keyName);
    uint32_t a[5] = { (uint32_t)key, (uint32_t)(key >> 32), s, (uint32_t)b1, (uint32_t)b2 };
    int32_t r = (int32_t)gcall("criWareUnity_SetDecryptionKey", a, 5);
    gfree(s);
    return r;
}

// --- Atom / FS configuration -------------------------------------------------

__attribute__((visibility("default"))) void criAtomUnity_SetConfigParameters(
        int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t a4, int32_t a5, int32_t a6,
        int32_t a7, int32_t a8, int32_t a9, int32_t a10, int32_t a11, float a12, int32_t a13,
        int32_t a14, int32_t a15, int32_t a16, void *a17) {
    if (!ensure()) return;
    static int once;
    if (!once) {
        once = 1;
        LOGI("SetConfigParameters: %d %d %d %d | %d %d %d %d %d | rate=%d ch=%d prev=%d "
             "srv=%.1f blocks=%d cat=%d bus=%d vr=%d ptr=%p",
             a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17);
    }
    uint32_t a[18] = { (uint32_t)a0, (uint32_t)a1, (uint32_t)a2, (uint32_t)a3, (uint32_t)a4,
                       (uint32_t)a5, (uint32_t)a6, (uint32_t)a7, (uint32_t)a8, (uint32_t)a9,
                       (uint32_t)a10, (uint32_t)a11, fbits(a12), (uint32_t)a13, (uint32_t)a14,
                       (uint32_t)a15, (uint32_t)a16, (uint32_t)(uintptr_t)a17 };
    gcall("criAtomUnity_SetConfigParameters", a, 18);
}

__attribute__((visibility("default"))) void criAtomUnity_SetConfigAdditionalParameters_ANDROID(
        int32_t a0, int32_t a1, int32_t a2, int32_t a3, void *a4) {
    if (!ensure()) return;
    // a0/a1 = Android low-latency voice pool (memory/streaming voices). Each low-latency voice gets
    // its own OpenSL player, but the emulator's fake OpenSL sink supports exactly one player: in
    // battle the 8 low-latency SE players replaced the music player's AudioTrack and nothing played.
    // With 0 low-latency voices every voice is mixed by CRI into the one standard output.
    LOGI("SetConfigAdditionalParameters_ANDROID(%d, %d, %d, %d, %p): low-latency voices forced to 0",
         a0, a1, a2, a3, a4);
    a0 = 0; a1 = 0;
    uint32_t a[5] = { (uint32_t)a0, (uint32_t)a1, (uint32_t)a2, (uint32_t)a3,
                      (uint32_t)(uintptr_t)a4 };
    gcall("criAtomUnity_SetConfigAdditionalParameters_ANDROID", a, 5);
}

__attribute__((visibility("default"))) void criAtomUnity_SetConfigAdditionalParameters_IOS(
        uint32_t a0, int32_t a1) {
    if (!ensure()) return;
    uint32_t a[2] = { a0, (uint32_t)a1 };
    gcall("criAtomUnity_SetConfigAdditionalParameters_IOS", a, 2);
}

__attribute__((visibility("default"))) void criAtomUnity_SetConfigAdditionalParameters_PC(int64_t a0) {
    if (!ensure()) return;
    uint32_t a[2] = { (uint32_t)a0, (uint32_t)(a0 >> 32) };
    gcall("criAtomUnity_SetConfigAdditionalParameters_PC", a, 2);
}

__attribute__((visibility("default"))) void criAtomUnity_Initialize(void) {
    if (!ensure()) return;
    gcall("criAtomUnity_Initialize", NULL, 0);
}
__attribute__((visibility("default"))) void criAtomUnity_ExecuteQueuedBeatSyncCallbacks(void) {
    /* no-op: no beat-sync callback is ever registered in the guest (SetBeatSyncCallback is a stub) */
}
__attribute__((visibility("default"))) void criAtomUnitySequencer_ExecuteQueuedEventCallbacks(void) {
    /* no-op: no sequencer callback is ever registered in the guest (SetEventCallback is a stub) */
}
__attribute__((visibility("default"))) void criFsUnity_Initialize(void) {
    if (!ensure()) return;
    gcall("criFsUnity_Initialize", NULL, 0);
}
__attribute__((visibility("default"))) void criFsUnity_SetConfigParameters(
        int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t a4) {
    if (!ensure()) return;
    uint32_t a[5] = { (uint32_t)a0, (uint32_t)a1, (uint32_t)a2, (uint32_t)a3, (uint32_t)a4 };
    gcall("criFsUnity_SetConfigParameters", a, 5);
}
__attribute__((visibility("default"))) void criFsUnity_SetConfigAdditionalParameters_ANDROID(int32_t a0) {
    if (!ensure()) return;
    uint32_t a[1] = { (uint32_t)a0 };
    gcall("criFsUnity_SetConfigAdditionalParameters_ANDROID", a, 1);
}

// --- ACB ---------------------------------------------------------------------

__attribute__((visibility("default"))) int32_t criAtomEx_RegisterAcfFile(
        void *binder, const char *acf, void *work, int32_t size) {
    if (!ensure()) return 0;
    uint32_t s = gstr(acf);
    uint32_t a[4] = { (uint32_t)(uintptr_t)binder, s, (uint32_t)(uintptr_t)work, (uint32_t)size };
    int32_t r = (int32_t)gcall("criAtomEx_RegisterAcfFile", a, 4);
    LOGI("RegisterAcfFile(%s) -> %d", acf ? acf : "(null)", r);
    if (!r) log_cri_error("RegisterAcfFile");
    // The path is deliberately not freed: CRI may keep the pointer (the ACF is
    // registered for the process lifetime and only a few paths are ever made).
    return r;
}

// --- debug: setprop debug.p64.mutebgm 1 silences the BGM players (cues from rm_*.acb or with
// no ACB), so the PCM meter in hostlibc ("content: nonzero") then measures SE + voices only.
static uint32_t g_bgm_acb[32];
static void *g_bgm_player[16];
static int dbg_mutebgm(void) {
    char v[PROP_VALUE_MAX] = {0};
    return __system_property_get("debug.p64.mutebgm", v) > 0 && v[0] == '1';
}
static int is_bgm_acb(uint32_t acb) {
    if (!acb) return 1;
    for (int i = 0; i < 32; i++) if (g_bgm_acb[i] == acb) return 1;
    return 0;
}
static void mark_bgm_player(void *pl, int on) {
    for (int i = 0; i < 16; i++) if (g_bgm_player[i] == pl) { if (!on) g_bgm_player[i] = 0; return; }
    if (!on) return;
    for (int i = 0; i < 16; i++) if (!g_bgm_player[i]) { g_bgm_player[i] = pl; return; }
}
static void *g_lc_player; static uint32_t g_lc_acb; static int g_lc_id; static char g_lc_name[64];
static void last_cue(void *pl, uint32_t acb, int id, const char *name) {
    g_lc_player = pl; g_lc_acb = acb; g_lc_id = id;
    snprintf(g_lc_name, sizeof g_lc_name, "%s", name ? name : "");
}
static int is_bgm_player(void *pl) {
    for (int i = 0; i < 16; i++) if (g_bgm_player[i] == pl) return 1;
    return 0;
}

__attribute__((visibility("default"))) void *criAtomExAcb_LoadAcbFile(
        void *binder, const char *acbPath, void *awbBinder, const char *awbPath,
        void *work, int32_t workSize) {
    if (!ensure()) return NULL;
    uint32_t sa = gstr(acbPath), sw = gstr(awbPath);
    uint32_t a[6] = { (uint32_t)(uintptr_t)binder, sa, (uint32_t)(uintptr_t)awbBinder, sw,
                      (uint32_t)(uintptr_t)work, (uint32_t)workSize };
    uint32_t r = gcall("criAtomExAcb_LoadAcbFile", a, 6);
    LOGI("LoadAcbFile(%s, %s) -> %#x", acbPath ? acbPath : "(null)", awbPath ? awbPath : "(null)", r);
    if (!r) log_cri_error("LoadAcbFile");
    if (r && acbPath && strstr(acbPath, "/rm_"))
        for (int i = 0; i < 32; i++) if (!g_bgm_acb[i]) { g_bgm_acb[i] = r; break; }
    // Not freed: the streaming AWB is opened lazily and CRI may still hold the
    // path pointer. A handful of ACBs are ever loaded, so the leak is bounded.
    return (void *)(uintptr_t)r;
}

// ACB handle -> guest copy of the in-memory ACB data, freed on criAtomExAcb_Release.
#define ACBDATA_SLOTS 256
static struct { uint32_t acb, data; } g_acbdata[ACBDATA_SLOTS];
static pthread_mutex_t g_acbdata_lock = PTHREAD_MUTEX_INITIALIZER;
static void acbdata_keep(uint32_t acb, uint32_t data) {
    pthread_mutex_lock(&g_acbdata_lock);
    int i;
    for (i = 0; i < ACBDATA_SLOTS && g_acbdata[i].acb; i++) {}
    if (i < ACBDATA_SLOTS) { g_acbdata[i].acb = acb; g_acbdata[i].data = data; }
    else LOGE("acbdata table full: ACB data %#x kept forever", data);
    pthread_mutex_unlock(&g_acbdata_lock);
}
static uint32_t acbdata_take(uint32_t acb) {
    uint32_t d = 0;
    pthread_mutex_lock(&g_acbdata_lock);
    for (int i = 0; i < ACBDATA_SLOTS; i++)
        if (g_acbdata[i].acb == acb) { d = g_acbdata[i].data; g_acbdata[i].acb = 0; g_acbdata[i].data = 0; break; }
    pthread_mutex_unlock(&g_acbdata_lock);
    return d;
}

__attribute__((visibility("default"))) void *criAtomExAcb_LoadAcbData(
        const void *data, int32_t size, void *work, const char *awbPath, void *awbWork,
        int32_t awbSize) {
    if (!ensure()) return NULL;
    uint32_t d = gtmp(data, size > 0 ? (uint32_t)size : 0);
    uint32_t sw = gstr(awbPath);
    uint32_t a[6] = { d, (uint32_t)size, (uint32_t)(uintptr_t)work, sw,
                      (uint32_t)(uintptr_t)awbWork, (uint32_t)awbSize };
    uint32_t r = gcall("criAtomExAcb_LoadAcbData", a, 6);
    LOGI("LoadAcbData(size=%d, awb=%s) -> %#x", size, awbPath ? awbPath : "(null)", r);
    if (!r) { log_cri_error("LoadAcbData"); gfree(d); return NULL; }
    // CRI does NOT copy the ACB bytes: the handle keeps pointing into this buffer until
    // criAtomExAcb_Release (Unity pins the managed byte[] for that reason). Freeing it here made
    // the guest heap reuse it: cue lookups in character ACBs failed (all attack/damage/hit SE
    // silent in battle) and later loads failed on the corrupted heap. Keep it until Release.
    acbdata_keep(r, d);
    return (void *)(uintptr_t)r;    // awb path: see LoadAcbFile
}

__attribute__((visibility("default"))) void criAtomExAcb_Release(void *acb) {
    if (!ensure()) return;
    uint32_t a[1] = { (uint32_t)(uintptr_t)acb };
    gcall("criAtomExAcb_Release", a, 1);
    uint32_t d = acbdata_take((uint32_t)(uintptr_t)acb);
    if (d) gfree(d);
}

// CueInfo: guest 32-bit layout {i32 id; i32 type; u32 name; u32 userData; i64 length;
// u16 categories[16]; ...}; the C# parser on arm64 reads {i32,i32,ptr8,ptr8,i64,
// u16[16] at 32}. Rebuild that with host copies of the two strings.
static char g_cue_name[256];
static char g_cue_user[256];

__attribute__((visibility("default"))) int32_t criAtomExAcb_GetCueInfoByName(
        void *acb, const char *name, void *hostInfo) {
    if (!ensure() || !hostInfo) return 0;
    uint32_t s = gstr(name);
    uint32_t g = gtmp(NULL, 160);
    uint32_t a[3] = { (uint32_t)(uintptr_t)acb, s, g };
    int32_t ok = (int32_t)gcall("criAtomExAcb_GetCueInfoByName", a, 3);
    static int shown;
    if (shown < 12) { shown++; LOGI("GetCueInfoByName(%s) -> %d", name ? name : "(null)", ok); }
    gfree(s);
    if (ok && g) {
        const unsigned char *p = (const unsigned char *)(uintptr_t)g;
        uint32_t id, type, np, up;
        int64_t len;
        memcpy(&id, p + 0, 4);
        memcpy(&type, p + 4, 4);
        memcpy(&np, p + 8, 4);
        memcpy(&up, p + 12, 4);
        memcpy(&len, p + 16, 8);
        g_cue_name[0] = g_cue_user[0] = 0;
        if (np) snprintf(g_cue_name, sizeof g_cue_name, "%s", (const char *)(uintptr_t)np);
        if (up) snprintf(g_cue_user, sizeof g_cue_user, "%s", (const char *)(uintptr_t)up);
        // The C# parser reads the 64-bit layout up to categories[16] at offset 32..63;
        // only those 64 bytes are written (the native buffer is larger).
        unsigned char *h = (unsigned char *)hostInfo;
        memset(h, 0, 64);
        memcpy(h + 0, &id, 4);
        memcpy(h + 4, &type, 4);
        uint64_t hp = (uint64_t)(uintptr_t)g_cue_name;
        memcpy(h + 8, &hp, 8);
        hp = (uint64_t)(uintptr_t)g_cue_user;
        memcpy(h + 16, &hp, 8);
        memcpy(h + 24, &len, 8);
        memcpy(h + 32, p + 24, 32);       // categories[16]
    }
    gfree(g);
    return ok;
}

// --- 3D listener / source ----------------------------------------------------

__attribute__((visibility("default"))) void *criAtomEx3dListener_Create(
        const void *config, void *work, int32_t size) {
    if (!ensure()) return NULL;
    uint32_t c = gtmp(config, 16);
    uint32_t a[3] = { c, (uint32_t)(uintptr_t)work, (uint32_t)size };
    uint32_t r = gcall("criAtomEx3dListener_Create", a, 3);
    gfree(c);
    return (void *)(uintptr_t)r;
}

static void listener_set(const char *fn, void *hn, const void *v) {
    uint32_t gv = gtmp(v, 12);
    uint32_t a[2] = { (uint32_t)(uintptr_t)hn, gv };
    gcall_async(fn, a, 2, gv, 0);
}

__attribute__((visibility("default"))) void criAtomEx3dListener_SetPosition(void *hn, const void *v) {
    if (ensure()) listener_set("criAtomEx3dListener_SetPosition", hn, v);
}
__attribute__((visibility("default"))) void criAtomEx3dListener_SetVelocity(void *hn, const void *v) {
    if (ensure()) listener_set("criAtomEx3dListener_SetVelocity", hn, v);
}
__attribute__((visibility("default"))) void criAtomEx3dListener_SetOrientation(
        void *hn, const void *front, const void *up) {
    if (!ensure()) return;
    uint32_t gf = gtmp(front, 12), gu = gtmp(up, 12);
    uint32_t a[3] = { (uint32_t)(uintptr_t)hn, gf, gu };
    gcall_async("criAtomEx3dListener_SetOrientation", a, 3, gf, gu);
}
__attribute__((visibility("default"))) void criAtomEx3dListener_Update(void *hn) {
    if (!ensure()) return;
    uint32_t a[1] = { (uint32_t)(uintptr_t)hn };
    gcall_async("criAtomEx3dListener_Update", a, 1, 0, 0);
}

__attribute__((visibility("default"))) void *criAtomEx3dSource_Create(
        const void *config, void *work, int32_t size) {
    if (!ensure()) return NULL;
    uint32_t c = gtmp(config, 16);
    uint32_t a[3] = { c, (uint32_t)(uintptr_t)work, (uint32_t)size };
    uint32_t r = gcall("criAtomEx3dSource_Create", a, 3);
    gfree(c);
    return (void *)(uintptr_t)r;
}
__attribute__((visibility("default"))) void criAtomEx3dSource_SetPosition(void *hn, const void *v) {
    if (ensure()) listener_set("criAtomEx3dSource_SetPosition", hn, v);
}
__attribute__((visibility("default"))) void criAtomEx3dSource_SetVelocity(void *hn, const void *v) {
    if (ensure()) listener_set("criAtomEx3dSource_SetVelocity", hn, v);
}
__attribute__((visibility("default"))) void criAtomEx3dSource_Update(void *hn) {
    if (!ensure()) return;
    uint32_t a[1] = { (uint32_t)(uintptr_t)hn };
    gcall_async("criAtomEx3dSource_Update", a, 1, 0, 0);
}

// --- player / category -------------------------------------------------------

__attribute__((visibility("default"))) void *criAtomExPlayer_Create(
        const void *config, void *work, int32_t size) {
    if (!ensure()) return NULL;
    uint32_t c = gtmp(config, 20);
    static int once;
    if (!once && config) {
        once = 1;
        const uint32_t *w = (const uint32_t *)config;
        LOGI("Player_Create config: %u %u %u %u %u", w[0], w[1], w[2], w[3], w[4]);
    }
    uint32_t a[3] = { c, (uint32_t)(uintptr_t)work, (uint32_t)size };
    uint32_t r = gcall("criAtomExPlayer_Create", a, 3);
    gfree(c);
    return (void *)(uintptr_t)r;
}
__attribute__((visibility("default"))) int32_t criAtomExPlayer_GetStatus(void *player) {
    if (!ensure()) return 0;
    uint32_t a[1] = { (uint32_t)(uintptr_t)player };
    return (int32_t)gcall("criAtomExPlayer_GetStatus", a, 1);
}
__attribute__((visibility("default"))) void criAtomExPlayer_SetCueId(
        void *player, void *acb, int32_t cueId) {
    if (!ensure()) return;
    uint32_t a[3] = { (uint32_t)(uintptr_t)player, (uint32_t)(uintptr_t)acb, (uint32_t)cueId };
    static int shown;
    if (shown < 10) { shown++; LOGI("SetCueId(player=%p acb=%p id=%d)", player, acb, cueId); }
    mark_bgm_player(player, is_bgm_acb((uint32_t)(uintptr_t)acb));
    last_cue(player, (uint32_t)(uintptr_t)acb, cueId, NULL);
    gcall_async("criAtomExPlayer_SetCueId", a, 3, 0, 0);
}
__attribute__((visibility("default"))) void criAtomExPlayer_SetCueName(
        void *player, void *acb, const char *name) {
    if (!ensure()) return;
    uint32_t a[3] = { (uint32_t)(uintptr_t)player, (uint32_t)(uintptr_t)acb, cri_shim_intern(name) };
    mark_bgm_player(player, acb && is_bgm_acb((uint32_t)(uintptr_t)acb));
    last_cue(player, (uint32_t)(uintptr_t)acb, -1, name);
    gcall_async("criAtomExPlayer_SetCueName", a, 3, 0, 0);
}
__attribute__((visibility("default"))) void criAtomExPlayer_SetVolume(void *player, float v) {
    if (!ensure()) return;
    if (is_bgm_player(player) && dbg_mutebgm()) v = 0.0f;
    uint32_t a[2] = { (uint32_t)(uintptr_t)player, fbits(v) };
    gcall_async("criAtomExPlayer_SetVolume", a, 2, 0, 0);
}
__attribute__((visibility("default"))) void criAtomExPlayer_SetPitch(void *player, float v) {
    if (!ensure()) return;
    uint32_t a[2] = { (uint32_t)(uintptr_t)player, fbits(v) };
    gcall_async("criAtomExPlayer_SetPitch", a, 2, 0, 0);
}
__attribute__((visibility("default"))) void criAtomExPlayer_SetSoundRendererType(
        void *player, int32_t type) {
    if (!ensure()) return;
    // CriAtomSource with androidUseLowLatencyVoicePool asks for Native (1 = HW1, the Android
    // low-latency voice pool). That pool has 0 voices here (see SetConfigAdditionalParameters_ANDROID),
    // so such players got no voice: hit/SE cues were silent while BGM (Asr) played. Route them to Asr.
    static int logged;
    if (type == 1) {
        if (!logged) { logged = 1; LOGI("SetSoundRendererType(Native) -> Asr (no low-latency pool)"); }
        type = 2;
    }
    uint32_t a[2] = { (uint32_t)(uintptr_t)player, (uint32_t)type };
    gcall_async("criAtomExPlayer_SetSoundRendererType", a, 2, 0, 0);
}
__attribute__((visibility("default"))) void criAtomExPlayer_Set3dListenerHn(void *player, void *hn) {
    if (!ensure()) return;
    uint32_t a[2] = { (uint32_t)(uintptr_t)player, (uint32_t)(uintptr_t)hn };
    gcall_async("criAtomExPlayer_Set3dListenerHn", a, 2, 0, 0);
}
__attribute__((visibility("default"))) void criAtomExPlayer_Set3dSourceHn(void *player, void *hn) {
    if (!ensure()) return;
    uint32_t a[2] = { (uint32_t)(uintptr_t)player, (uint32_t)(uintptr_t)hn };
    gcall_async("criAtomExPlayer_Set3dSourceHn", a, 2, 0, 0);
}
__attribute__((visibility("default"))) uint32_t criAtomExPlayer_Start(void *player) {
    if (!ensure()) return 0;
    uint32_t a[1] = { (uint32_t)(uintptr_t)player };
    int mute = dbg_mutebgm(), bgm = is_bgm_player(player);
    if (mute && bgm) {
        uint32_t v[2] = { a[0], fbits(0.0f) };
        gcall_async("criAtomExPlayer_SetVolume", v, 2, 0, 0);
    }
    uint32_t r = gcall("criAtomExPlayer_Start", a, 1);
    if (r == 0xFFFFFFFFu) {
        static int nf;
        if (nf < 100) {
            nf++;
            if (g_lc_player == player)
                LOGI("Player_Start FAILED #%d player=%p cue acb=%#x id=%d name='%s'", nf, player,
                     g_lc_acb, g_lc_id, g_lc_name);
            else
                LOGI("Player_Start FAILED #%d player=%p (cue unknown)", nf, player);
            if (nf <= 5) log_cri_error("Player_Start");
        }
    }
    static int n;
    if (n < 5 || (mute && n < 200)) {
        n++;
        LOGI("Player_Start #%d player=%p%s -> %u", n, player, bgm ? " (bgm)" : "", r);
    }
    return r;
}
__attribute__((visibility("default"))) void criAtomExPlayer_Stop(void *player) {
    if (!ensure()) return;
    uint32_t a[1] = { (uint32_t)(uintptr_t)player };
    gcall_async("criAtomExPlayer_Stop", a, 1, 0, 0);
}
__attribute__((visibility("default"))) void criAtomExPlayer_UpdateAll(void *player) {
    if (!ensure()) return;
    uint32_t a[1] = { (uint32_t)(uintptr_t)player };
    gcall("criAtomExPlayer_UpdateAll", a, 1);
}
__attribute__((visibility("default"))) void criAtomExCategory_SetVolumeByName(
        const char *name, float volume) {
    if (!ensure()) return;
    uint32_t s = cri_shim_intern(name);  // interned: same name -> same pointer, so calls coalesce
    uint32_t a[2] = { s, fbits(volume) };
    gcall_async("criAtomExCategory_SetVolumeByName", a, 2, 0, 0);
}