// armhost - EGL and GLES forwarding.
//
// The guest reaches GL two ways: direct imports (libcri imports a few, libunity
// imports only EGL) and through eglGetProcAddress, which returns a guest-callable
// pointer. Both end up here: every entry is a host wrapper that converts the
// softfp arguments and calls the real driver function.
//
// Unity imports *only* EGL and resolves all of GL through eglGetProcAddress, so
// that function returning a thunk is the hinge the whole renderer hangs on.

#include "hostlibc.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "alog.h"

// Round 141: logcat and the pullable file get the same record (alog.c).
#define LOGE(...) armhost_log(ANDROID_LOG_ERROR, "armgl", __VA_ARGS__)
#define LOGI(...) armhost_log(ANDROID_LOG_INFO, "armgl", __VA_ARGS__)

#define GCPU (armhost_cpu)
#define A0 (GCPU->arg[0])
#define A1 (GCPU->arg[1])
#define A2 (GCPU->arg[2])
#define A3 (GCPU->arg[3])
#define stack_word(i) (*(const uint32_t *)(uintptr_t)(GCPU->sp + 4u * (i)))

typedef void *gptr;
typedef void (*gfn)(void);

typedef struct {
    int loaded;
    gfn (*get_proc)(const char *);
    gptr (*GetDisplay)(void *);
    int (*Initialize)(void *, int *, int *);
    int (*Terminate)(void *);
    int (*ChooseConfig)(void *, const int *, void **, int, int *);
    int (*GetConfigs)(void *, void **, int, int *);
    int (*GetConfigAttrib)(void *, void *, int, int *);
    void *(*CreateWindowSurface)(void *, void *, void *, const int *);
    void *(*CreatePbufferSurface)(void *, void *, const int *);
    int (*DestroySurface)(void *, void *);
    void *(*CreateContext)(void *, void *, void *, const int *);
    int (*DestroyContext)(void *, void *);
    int (*MakeCurrent)(void *, void *, void *, void *);
    void *(*GetCurrentContext)(void);
    void *(*GetCurrentSurface)(int);
    int (*GetError)(void);
    const char *(*QueryString)(void *, int);
    int (*QuerySurface)(void *, void *, int, int *);
    int (*SwapBuffers)(void *, void *);
    int (*SwapInterval)(void *, int);
} egl_api;
static egl_api egl;

// Round 132: the GL half lives in the generated gles_gen.c (264 entry points,
// resolved on the first GL call).  egl.c keeps only the EGL forwarders and the
// dispatch that joins the two tables.

#define RESOLVE(obj, field, name) \
    do { *(void **)(&(obj).field) = dlsym(h, name); } while (0)

static int load_libs(void) {
    if (egl.loaded) return 0;
    {
        void *h = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
        if (!h) { LOGE("cannot open libEGL.so: %s", dlerror()); }
        else {
            RESOLVE(egl, get_proc, "eglGetProcAddress");
            RESOLVE(egl, GetDisplay, "eglGetDisplay");
            RESOLVE(egl, Initialize, "eglInitialize");
            RESOLVE(egl, Terminate, "eglTerminate");
            RESOLVE(egl, ChooseConfig, "eglChooseConfig");
            RESOLVE(egl, GetConfigs, "eglGetConfigs");
            RESOLVE(egl, GetConfigAttrib, "eglGetConfigAttrib");
            RESOLVE(egl, CreateWindowSurface, "eglCreateWindowSurface");
            RESOLVE(egl, CreatePbufferSurface, "eglCreatePbufferSurface");
            RESOLVE(egl, DestroySurface, "eglDestroySurface");
            RESOLVE(egl, CreateContext, "eglCreateContext");
            RESOLVE(egl, DestroyContext, "eglDestroyContext");
            RESOLVE(egl, MakeCurrent, "eglMakeCurrent");
            RESOLVE(egl, GetCurrentContext, "eglGetCurrentContext");
            RESOLVE(egl, GetCurrentSurface, "eglGetCurrentSurface");
            RESOLVE(egl, GetError, "eglGetError");
            RESOLVE(egl, QueryString, "eglQueryString");
            RESOLVE(egl, QuerySurface, "eglQuerySurface");
            RESOLVE(egl, SwapBuffers, "eglSwapBuffers");
            RESOLVE(egl, SwapInterval, "eglSwapInterval");
            // Round 145: eglSwapBuffers is the only entry that was ever
            // reported as "not resolved" - and the report was wrong (the
            // counter printed the number of *null* functions, which was 0).
            // Still, if a vendor libEGL hides it from the dynamic symbol table,
            // ask the driver's own resolver before declaring the present path
            // dead. This is the same pointer eglGetProcAddress would hand the
            // guest, so it is the right function to call.
            if (!egl.SwapBuffers && egl.get_proc) {
                egl.SwapBuffers = (int (*)(void *, void *))egl.get_proc("eglSwapBuffers");
                if (egl.SwapBuffers)
                    LOGE("eglSwapBuffers: not exported by libEGL.so; resolved "
                         "through eglGetProcAddress -> %p", (void *)egl.SwapBuffers);
            }
            egl.loaded = 1;
            // Round 145: say exactly what the driver handle resolved to, so a
            // missing present function is a fact in the log and not an
            // inference from a counter's label.
            LOGE("egl: libEGL.so=%p resolved get_proc=%p GetDisplay=%p "
                 "CreateWindowSurface=%p MakeCurrent=%p SwapBuffers=%p "
                 "SwapInterval=%p GetError=%p",
                 h, (void *)egl.get_proc, (void *)egl.GetDisplay,
                 (void *)egl.CreateWindowSurface, (void *)egl.MakeCurrent,
                 (void *)egl.SwapBuffers, (void *)egl.SwapInterval,
                 (void *)egl.GetError);
        }
    }
    return egl.loaded ? 0 : -1;
}

// --- round 115: one handle table, and declared translation for EGL ----------
// Guest code stores handles in 32-bit words while the driver hands out 64-bit
// pointers. Every object that crosses the boundary - EGLDisplay, EGLSurface,
// EGLContext, EGLConfig, ANativeWindow, AAssetManager, AAsset - is registered
// here: h2g()/armhost_to_guest() returns the guest word, minting one on first
// sight, and g2h()/armhost_from_guest() maps a guest word back. An unknown
// non-zero guest word is NEVER forwarded to the driver: the EGL layer rejects
// it with the error the entry point declares (egl_prepare below).
#define HANDLE_MAX 1024
static struct { uint32_t g; void *h; } g_handles[HANDLE_MAX];
static int g_nhandles;
static pthread_mutex_t g_handle_lock_ = PTHREAD_MUTEX_INITIALIZER;
static uint64_t h2g_minted_, g2h_ok_, g2h_unknown_, h2g_full_;

uint32_t armhost_to_guest(void *p) {
    if (!p) return 0;
    pthread_mutex_lock(&g_handle_lock_);
    uint32_t g = 0;
    for (int i = 0; i < g_nhandles; i++) {
        if (g_handles[i].h == p) {
            g = g_handles[i].g;
            break;
        }
    }
    if (!g) {
        if (g_nhandles < HANDLE_MAX) {
            g = 0x00010000u + (uint32_t)g_nhandles;
            g_handles[g_nhandles].g = g;
            g_handles[g_nhandles].h = p;
            g_nhandles++;
            h2g_minted_++;
        } else if (h2g_full_++ == 0) {
            LOGE("handle table full (%d): %p cannot be given a guest handle",
                 HANDLE_MAX, p);
        }
    }
    pthread_mutex_unlock(&g_handle_lock_);
    return g;
}

void *armhost_from_guest(uint32_t g) {
    if (!g) return 0;
    pthread_mutex_lock(&g_handle_lock_);
    void *h = 0;
    for (int i = 0; i < g_nhandles; i++) {
        if (g_handles[i].g == g) {
            h = g_handles[i].h;
            break;
        }
    }
    pthread_mutex_unlock(&g_handle_lock_);
    if (h) g2h_ok_++;
    else g2h_unknown_++;
    return h;
}

// Round 115: the EGL driver's error codes we can report without including the
// driver headers. Only the ones a rejected handle can produce are needed.
#define EGLERR_BAD_CONFIG        0x3005
#define EGLERR_BAD_CONTEXT       0x3006
#define EGLERR_BAD_DISPLAY       0x3008
#define EGLERR_BAD_NATIVE_WINDOW 0x300B
#define EGLERR_BAD_SURFACE       0x300D

// Which register arguments (and which return value) carry a handle. A table
// entry declares this next to its handler so a new entry point cannot silently
// forward a guest word: egl_prepare() translates or rejects every declared
// argument before the handler runs.
enum { AK_NONE = 0, AK_DISPLAY, AK_SURFACE, AK_CONTEXT, AK_CONFIG, AK_WINDOW };

typedef struct {
    const char *name;
    uint8_t a[4];       // AK_* per register argument
    uint8_t ret;        // AK_* of the returned handle (AK_NONE: scalar/pointer)
    uint32_t err[4];    // EGL error for an unknown handle in argument i
    uint64_t calls, rejects;
} egl_spec;

static _Thread_local void *egl_arg[4];
static uint64_t egl_calls_, egl_rejects_, egl_swaps_, egl_swap_null_;
static int egl_setup_logged_;

// Round 145: a present is only a present if the driver says so. The shim used
// to count the guest's calls and stop there, and the dump's "(no host fn=N)"
// label was read as "the host function was never resolved" when it actually
// means "N calls found the host function NULL" (measured N = 0, i.e. every
// swap reached the driver). These counters keep the driver's answer next to
// the call count: ok = returned EGL_TRUE, fail = returned EGL_FALSE, and the
// last error is what the swap left in the driver after a failure.
static uint64_t egl_swap_ok_, egl_swap_fail_, egl_swap_logs_;
static uint32_t egl_swap_last_ret_, egl_swap_last_err_;
static int egl_swap_have_last_;

// Window surfaces are created and destroyed repeatedly by Unity's
// nativeRecreateGfxState path. A swap on a surface this layer has already
// destroyed is a driver-level EGL_BAD_SURFACE and presents nothing, which is a
// different failure from "the frame is black", so the two are separated.
#define EGL_SURF_MAX 128
static struct { void *h; int live; } g_surfs[EGL_SURF_MAX];
static int g_nsurfs;
static uint64_t egl_win_created_, egl_win_destroyed_, egl_win_pb_;
static pthread_mutex_t g_surf_lock = PTHREAD_MUTEX_INITIALIZER;

static void surf_created(void *h, int window) {
    if (!h) return;
    pthread_mutex_lock(&g_surf_lock);
    int i;
    for (i = 0; i < g_nsurfs; i++)
        if (g_surfs[i].h == h) { g_surfs[i].live = 1; break; }
    if (i == g_nsurfs && g_nsurfs < EGL_SURF_MAX) {
        g_surfs[g_nsurfs].h = h;
        g_surfs[g_nsurfs].live = 1;
        g_nsurfs++;
    }
    if (window) egl_win_created_++; else egl_win_pb_++;
    pthread_mutex_unlock(&g_surf_lock);
}

static void surf_destroyed(void *h) {
    if (!h) return;
    pthread_mutex_lock(&g_surf_lock);
    for (int i = 0; i < g_nsurfs; i++)
        if (g_surfs[i].h == h) { g_surfs[i].live = 0; break; }
    egl_win_destroyed_++;
    pthread_mutex_unlock(&g_surf_lock);
}

// 1 = live, 0 = never created here, -1 = created and destroyed.
static int surf_state(void *h) {
    int st = 0;
    pthread_mutex_lock(&g_surf_lock);
    for (int i = 0; i < g_nsurfs; i++)
        if (g_surfs[i].h == h) { st = g_surfs[i].live ? 1 : -1; break; }
    pthread_mutex_unlock(&g_surf_lock);
    return st;
}

static const char *ak_name(int k) {
    switch (k) {
    case AK_DISPLAY: return "display";
    case AK_SURFACE: return "surface";
    case AK_CONTEXT: return "context";
    case AK_CONFIG: return "config";
    case AK_WINDOW: return "window";
    default: return "?";
    }
}

// 0 = call may proceed, every declared handle argument is in egl_arg[].
// 1 = a handle is null/unknown; the caller must return *err without calling the
//     driver. Rejections are counted and the first one per entry point is
//     logged with the entry name, the raw word and the argument kind.
static int egl_prepare(egl_spec *s, uint32_t *err) {
    s->calls++;
    egl_calls_++;
    for (int i = 0; i < 4; i++) {
        egl_arg[i] = 0;
        int k = s->a[i];
        if (!k) continue;
        uint32_t raw = GCPU->arg[i];
        // EGL_NO_SURFACE / EGL_NO_CONTEXT are legal null handles.
        int nullable = (k == AK_SURFACE || k == AK_CONTEXT);
        if (!raw) {
            if (nullable) continue;
            s->rejects++;
            egl_rejects_++;
            if (s->rejects == 1)
                LOGE("egl %s: null %s handle rejected (arg %d)", s->name,
                     ak_name(k), i);
            *err = s->err[i];
            return 1;
        }
        void *h = armhost_from_guest(raw);
        if (!h) {
            s->rejects++;
            egl_rejects_++;
            if (s->rejects == 1)
                LOGE("egl %s: unknown guest handle %#x (%s, arg %d) rejected",
                     s->name, raw, ak_name(k), i);
            *err = s->err[i];
            return 1;
        }
        egl_arg[i] = h;
    }
    if (s->calls == 1) {
        char b[240];
        int n = 0;
        for (int i = 0; i < 4; i++) {
            int k = s->a[i];
            int w;
            if (k && egl_arg[i])
                w = snprintf(b + n, sizeof b - (size_t)n, " a%d=%#x->%p", i,
                             (unsigned)GCPU->arg[i], egl_arg[i]);
            else
                w = snprintf(b + n, sizeof b - (size_t)n, " a%d=%#x", i,
                             (unsigned)GCPU->arg[i]);
            if (w <= 0 || n + w >= (int)sizeof b) break;
            n += w;
        }
        b[n] = 0;
        LOGE("egl %s #1:%s", s->name, b);
    }
    return 0;
}


// Host strings cannot be handed to the guest: copy them into the arena.
static uint32_t guest_str(emu *e, const char *s) {
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    uint32_t p = emu_alloc(e, (uint32_t)n);
    if (p) memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

// --- round 115: EGL entry points with declared handle translation ----------

static egl_spec spec_eglGetDisplay = {
    "eglGetDisplay", {0, 0, 0, 0}, AK_DISPLAY, {0, 0, 0, 0}, 0, 0};
static egl_spec spec_eglInitialize = {
    "eglInitialize", {AK_DISPLAY, 0, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, 0, 0, 0}, 0, 0};
static egl_spec spec_eglTerminate = {
    "eglTerminate", {AK_DISPLAY, 0, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, 0, 0, 0}, 0, 0};
static egl_spec spec_eglChooseConfig = {
    "eglChooseConfig", {AK_DISPLAY, 0, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, 0, 0, 0}, 0, 0};
static egl_spec spec_eglGetConfigs = {
    "eglGetConfigs", {AK_DISPLAY, 0, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, 0, 0, 0}, 0, 0};
static egl_spec spec_eglGetConfigAttrib = {
    "eglGetConfigAttrib", {AK_DISPLAY, AK_CONFIG, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_CONFIG, 0, 0}, 0, 0};
static egl_spec spec_eglCreateWindowSurface = {
    "eglCreateWindowSurface", {AK_DISPLAY, AK_CONFIG, AK_WINDOW, 0}, AK_SURFACE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_CONFIG, EGLERR_BAD_NATIVE_WINDOW, 0}, 0, 0};
static egl_spec spec_eglCreatePbufferSurface = {
    "eglCreatePbufferSurface", {AK_DISPLAY, AK_CONFIG, 0, 0}, AK_SURFACE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_CONFIG, 0, 0}, 0, 0};
static egl_spec spec_eglDestroySurface = {
    "eglDestroySurface", {AK_DISPLAY, AK_SURFACE, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_SURFACE, 0, 0}, 0, 0};
static egl_spec spec_eglCreateContext = {
    "eglCreateContext", {AK_DISPLAY, AK_CONFIG, AK_CONTEXT, 0}, AK_CONTEXT,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_CONFIG, EGLERR_BAD_CONTEXT, 0}, 0, 0};
static egl_spec spec_eglDestroyContext = {
    "eglDestroyContext", {AK_DISPLAY, AK_CONTEXT, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_CONTEXT, 0, 0}, 0, 0};
static egl_spec spec_eglMakeCurrent = {
    "eglMakeCurrent", {AK_DISPLAY, AK_SURFACE, AK_SURFACE, AK_CONTEXT}, AK_NONE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_SURFACE, EGLERR_BAD_SURFACE,
     EGLERR_BAD_CONTEXT}, 0, 0};
static egl_spec spec_eglGetCurrentContext = {
    "eglGetCurrentContext", {0, 0, 0, 0}, AK_CONTEXT, {0, 0, 0, 0}, 0, 0};
static egl_spec spec_eglGetCurrentSurface = {
    "eglGetCurrentSurface", {0, 0, 0, 0}, AK_SURFACE, {0, 0, 0, 0}, 0, 0};
static egl_spec spec_eglGetError = {
    "eglGetError", {0, 0, 0, 0}, AK_NONE, {0, 0, 0, 0}, 0, 0};
static egl_spec spec_eglQueryString = {
    "eglQueryString", {AK_DISPLAY, 0, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, 0, 0, 0}, 0, 0};
static egl_spec spec_eglQuerySurface = {
    "eglQuerySurface", {AK_DISPLAY, AK_SURFACE, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_SURFACE, 0, 0}, 0, 0};
static egl_spec spec_eglSwapBuffers = {
    "eglSwapBuffers", {AK_DISPLAY, AK_SURFACE, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, EGLERR_BAD_SURFACE, 0, 0}, 0, 0};
static egl_spec spec_eglSwapInterval = {
    "eglSwapInterval", {AK_DISPLAY, 0, 0, 0}, AK_NONE,
    {EGLERR_BAD_DISPLAY, 0, 0, 0}, 0, 0};
static egl_spec spec_eglGetProcAddress = {
    "eglGetProcAddress", {0, 0, 0, 0}, AK_NONE, {0, 0, 0, 0}, 0, 0};

// Config arrays are the second half of the handle problem: the host writes
// 8-byte EGLConfig pointers and the guest owns a 32-bit array, so the host call
// fills a local array and each entry is minted into a guest handle. No host
// pointer ever lands in guest memory.
#define EGL_CONFIG_MAX 256

static uint32_t h_eglGetDisplay(emu *e) {
    uint32_t err = 0;
    if (egl_prepare(&spec_eglGetDisplay, &err)) return err;
    load_libs();
    return armhost_to_guest(egl.GetDisplay ? egl.GetDisplay((void *)(uintptr_t)A0) : 0);
}

static uint32_t h_eglInitialize(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglInitialize, &err)) return err;
    return egl.Initialize ? (uint32_t)egl.Initialize(egl_arg[0],
                                                     (int *)(uintptr_t)A1,
                                                     (int *)(uintptr_t)A2)
                          : 0;
}

static uint32_t h_eglTerminate(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglTerminate, &err)) return err;
    return egl.Terminate ? (uint32_t)egl.Terminate(egl_arg[0]) : 0;
}

static uint32_t h_eglChooseConfig(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglChooseConfig, &err)) return err;
    uint32_t guest_cfgs = A2;
    int config_size = (int)A3;
    uint32_t guest_num = stack_word(0);
    if (!egl.ChooseConfig) return 0;
    void *hostcfg[EGL_CONFIG_MAX];
    int cap = config_size;
    if (cap > EGL_CONFIG_MAX) cap = EGL_CONFIG_MAX;
    if (cap < 0) cap = 0;
    int num = 0;
    int r = egl.ChooseConfig(egl_arg[0], (const int *)(uintptr_t)A1,
                             (guest_cfgs && cap) ? (void **)hostcfg : 0, cap,
                             &num);
    if (r && guest_cfgs && cap) {
        int n = num < cap ? num : cap;
        for (int i = 0; i < n; i++)
            ((uint32_t *)(uintptr_t)guest_cfgs)[i] = armhost_to_guest(hostcfg[i]);
    }
    if (guest_num) *(int *)(uintptr_t)guest_num = num;
    return (uint32_t)r;
}

static uint32_t h_eglGetConfigs(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglGetConfigs, &err)) return err;
    uint32_t guest_cfgs = A1;
    int config_size = (int)A2;
    uint32_t guest_num = A3;
    if (!egl.GetConfigs) return 0;
    void *hostcfg[EGL_CONFIG_MAX];
    int cap = config_size;
    if (cap > EGL_CONFIG_MAX) cap = EGL_CONFIG_MAX;
    if (cap < 0) cap = 0;
    int num = 0;
    int r = egl.GetConfigs(egl_arg[0], (guest_cfgs && cap) ? (void **)hostcfg : 0,
                           cap, &num);
    if (r && guest_cfgs && cap) {
        int n = num < cap ? num : cap;
        for (int i = 0; i < n; i++)
            ((uint32_t *)(uintptr_t)guest_cfgs)[i] = armhost_to_guest(hostcfg[i]);
    }
    if (guest_num) *(int *)(uintptr_t)guest_num = num;
    return (uint32_t)r;
}

static uint32_t h_eglGetConfigAttrib(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglGetConfigAttrib, &err)) return err;
    return egl.GetConfigAttrib ? (uint32_t)egl.GetConfigAttrib(
                                     egl_arg[0], egl_arg[1], (int)A2,
                                     (int *)(uintptr_t)A3)
                               : 0;
}

static uint32_t h_eglCreateWindowSurface(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglCreateWindowSurface, &err)) return err;
    void *s = egl.CreateWindowSurface
                  ? egl.CreateWindowSurface(egl_arg[0], egl_arg[1], egl_arg[2],
                                            (const int *)(uintptr_t)A3)
                  : 0;
    surf_created(s, 1);
    // Round 145: the size the driver gave the surface, next to the window it
    // came from, because a 0x0 or stale window surface is exactly how a present
    // path can be live and still show nothing.
    int w = -1, h = -1;
    if (s && egl.QuerySurface) {
        if (!egl.QuerySurface(egl_arg[0], s, 0x3057, &w)) w = -1;
        if (!egl.QuerySurface(egl_arg[0], s, 0x3056, &h)) h = -1;
    }
    if (egl_win_created_ <= 8 || (egl_win_created_ % 64) == 0)
        LOGE("eglCreateWindowSurface #%llu: window=%p -> %p (%dx%d)",
             (unsigned long long)egl_win_created_, egl_arg[2], s, w, h);
    return armhost_to_guest(s);
}

static uint32_t h_eglCreatePbufferSurface(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglCreatePbufferSurface, &err)) return err;
    void *s = egl.CreatePbufferSurface
                  ? egl.CreatePbufferSurface(egl_arg[0], egl_arg[1],
                                             (const int *)(uintptr_t)A2)
                  : 0;
    surf_created(s, 0);
    return armhost_to_guest(s);
}

static uint32_t h_eglDestroySurface(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglDestroySurface, &err)) return err;
    int r = egl.DestroySurface ? (int)egl.DestroySurface(egl_arg[0], egl_arg[1])
                               : 0;
    surf_destroyed(egl_arg[1]);
    if (egl_win_destroyed_ <= 8 || (egl_win_destroyed_ % 64) == 0)
        LOGE("eglDestroySurface #%llu: surface=%p -> %d",
             (unsigned long long)egl_win_destroyed_, egl_arg[1], r);
    return (uint32_t)r;
}

static uint32_t h_eglCreateContext(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglCreateContext, &err)) return err;
    void *c = egl.CreateContext
                  ? egl.CreateContext(egl_arg[0], egl_arg[1], egl_arg[2],
                                      (const int *)(uintptr_t)A3)
                  : 0;
    return armhost_to_guest(c);
}

static uint32_t h_eglDestroyContext(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglDestroyContext, &err)) return err;
    return egl.DestroyContext ? (uint32_t)egl.DestroyContext(egl_arg[0], egl_arg[1])
                              : 0;
}

static uint32_t h_eglMakeCurrent(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglMakeCurrent, &err)) return err;
    int r = egl.MakeCurrent ? (int)egl.MakeCurrent(egl_arg[0], egl_arg[1],
                                                   egl_arg[2], egl_arg[3])
                            : 0;
    // Round 115 audit: the first successful MakeCurrent is the point where the
    // display/config/surface/context translations have all run. Print the
    // aggregate counters here as well as in the periodic dump, because a run
    // that dies in audio init (as this one does) never reaches the next dump.
    if (r && !egl_setup_logged_) {
        egl_setup_logged_ = 1;
        LOGE("egl: after MakeCurrent entry calls=%llu rejected=%llu | handles "
             "minted=%llu translated=%llu unknown=%llu table-full=%llu",
             (unsigned long long)egl_calls_, (unsigned long long)egl_rejects_,
             (unsigned long long)h2g_minted_, (unsigned long long)g2h_ok_,
             (unsigned long long)g2h_unknown_, (unsigned long long)h2g_full_);
    }
    return (uint32_t)r;
}

static uint32_t h_eglGetCurrentContext(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglGetCurrentContext, &err)) return err;
    load_libs();
    return armhost_to_guest(egl.GetCurrentContext ? egl.GetCurrentContext() : 0);
}

static uint32_t h_eglGetCurrentSurface(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglGetCurrentSurface, &err)) return err;
    load_libs();
    return armhost_to_guest(egl.GetCurrentSurface ? egl.GetCurrentSurface((int)A0) : 0);
}

static uint32_t h_eglGetError(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglGetError, &err)) return err;
    load_libs();
    return egl.GetError ? (uint32_t)egl.GetError() : 0;
}

static uint32_t h_eglQueryString(emu *e) {
    uint32_t err = 0;
    if (egl_prepare(&spec_eglQueryString, &err)) return err;
    load_libs();
    if (!egl.QueryString) return 0;
    return guest_str(e, egl.QueryString(egl_arg[0], (int)A1));
}

static uint32_t h_eglQuerySurface(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglQuerySurface, &err)) return err;
    return egl.QuerySurface ? (uint32_t)egl.QuerySurface(egl_arg[0], egl_arg[1],
                                                         (int)A2,
                                                         (int *)(uintptr_t)A3)
                            : 0;
}

// ===========================================================================
// Round 146: what the game does with GL, per presented frame.
//
// Round 145 proved the present path (46/46 EGL_TRUE) and that the buffer read
// back at swap time was opaque black, but one glReadPixels cannot separate
// "the engine is still on a black loading screen" from "its draws never reach
// this surface". So every GL entry point the game calls is counted, and at each
// eglSwapBuffers the counters since the previous swap are printed together with
// the state that can silently discard a draw (framebuffer binding, viewport,
// colour mask, scissor, blend) and a pixel sample of the buffer about to be
// presented.
//
// Error accounting is split three ways, because one glGetError() consumes the
// error and would otherwise hide the others:
//   game_checks/game_errs  what the *game's own* glGetError() calls returned
//                          (the thunk's return value, observed, never drained);
//   pending                errors already waiting when the frame was probed
//                          (drained, so the probe starts clean, and reported
//                          with the draw that most likely produced them);
//   probe                  errors the probe itself made (0 is the target).
// The probe uses only pnames valid for the context's GL version (the draw/read
// framebuffer bindings are GLES3; GL_FRAMEBUFFER_BINDING is valid in both),
// because the round-145 probe's `glerr=0x501`/`0x502` were stale game errors
// that it then consumed, not the probe's own.
// ===========================================================================
static void *g_gles;
static int g_gl_loaded;
static void (*p_glGetIntegerv)(unsigned, int *);
static void (*p_glReadPixels)(int, int, int, int, unsigned, unsigned, void *);
static unsigned (*p_glGetErrorFn)(void);
static const unsigned char *(*p_glGetStringFn)(unsigned);
static void (*p_glGetProgramivFn)(unsigned, unsigned, int *);
static void (*p_glGetAttachedShadersFn)(unsigned, int, int *, unsigned *);
static void (*p_glGetShaderSourceFn)(unsigned, int, int *, char *);
static void (*p_glGetShaderivFn)(unsigned, unsigned, int *);
// Round 147: the texture-storage path. glTexStorage2D needs its own handler so
// an internal format the host rejects can be substituted before the engine uses
// the (otherwise empty) texture; the rest is what the fallback and its probes
// have to be able to call.
static void (*p_glTexStorage2D_fn)(unsigned, int, unsigned, int, int);
static void (*p_glGenTextures_fn)(int, unsigned *);
static void (*p_glDeleteTextures_fn)(int, const unsigned *);
static void (*p_glBindTexture_fn)(unsigned, unsigned);
static void (*p_glGetBufferParameteriv_fn)(unsigned, unsigned, int *);
static void (*p_glGetTexLevelParameteriv_fn)(unsigned, int, unsigned, int *);
static const unsigned char *(*p_glGetStringiFn)(unsigned, unsigned);
static int g_gl_major = 2;
static char g_gl_version[64];

static void gl_load(void) {
    if (g_gl_loaded) return;
    g_gl_loaded = 1;
    g_gles = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
    if (g_gles) {
        *(void **)&p_glGetIntegerv = dlsym(g_gles, "glGetIntegerv");
        *(void **)&p_glReadPixels = dlsym(g_gles, "glReadPixels");
        *(void **)&p_glGetErrorFn = dlsym(g_gles, "glGetError");
        *(void **)&p_glGetStringFn = dlsym(g_gles, "glGetString");
        *(void **)&p_glGetProgramivFn = dlsym(g_gles, "glGetProgramiv");
        *(void **)&p_glGetAttachedShadersFn = dlsym(g_gles, "glGetAttachedShaders");
        *(void **)&p_glGetShaderSourceFn = dlsym(g_gles, "glGetShaderSource");
        *(void **)&p_glGetShaderivFn = dlsym(g_gles, "glGetShaderiv");
        *(void **)&p_glTexStorage2D_fn = dlsym(g_gles, "glTexStorage2D");
        *(void **)&p_glGenTextures_fn = dlsym(g_gles, "glGenTextures");
        *(void **)&p_glDeleteTextures_fn = dlsym(g_gles, "glDeleteTextures");
        *(void **)&p_glBindTexture_fn = dlsym(g_gles, "glBindTexture");
        *(void **)&p_glGetBufferParameteriv_fn =
            dlsym(g_gles, "glGetBufferParameteriv");
        *(void **)&p_glGetTexLevelParameteriv_fn =
            dlsym(g_gles, "glGetTexLevelParameteriv");
        *(void **)&p_glGetStringiFn = dlsym(g_gles, "glGetStringi");
    }
    g_gl_version[0] = 0;
    if (p_glGetStringFn) {
        const unsigned char *v = p_glGetStringFn(0x1F02);   // GL_VERSION
        if (v) {
            snprintf(g_gl_version, sizeof g_gl_version, "%s", (const char *)v);
            const char *p = strstr(g_gl_version, "OpenGL ES ");
            if (p) g_gl_major = atoi(p + 10);
        }
    }
    LOGE("gl trace: libGLESv2.so=%p get_integerv=%p read_pixels=%p get_error=%p "
         "version=\"%s\" (major=%d)", g_gles, (void *)p_glGetIntegerv,
         (void *)p_glReadPixels, (void *)p_glGetErrorFn,
         g_gl_version[0] ? g_gl_version : "?", g_gl_major);
}

// One counter set for the whole run; gl_frame_report() prints the delta since
// the previous frame, so a zero delta means "this frame did not draw".
typedef struct {
    uint64_t calls, draws, draws_arrays, draws_indexed, draws_inst, clears,
        clear_colors, progbinds, texbinds, fbobinds, viewports, vtxptr,
        bufferdata, shaders, programs, links, teximg, enables;
    // Round 147: the upload path the black blit depends on. `teximg` only ever
    // counted glTexImage2D, which Unity 2017.4 on GLES3 does not use: it makes
    // textures immutable with glTexStorage2D and uploads with glTexSubImage2D,
    // so "teximg=0" was true even when an upload was attempted. These count the
    // calls that matter, and texbytes the pixels that actually reached the GPU.
    uint64_t texstorage, texsub, texbytes;
    uint32_t clear_mask, prog_last, tex_last, fbo_last, fbo_target;
    float clear_rgba[4];
    int vp[4];
    uint64_t game_checks, game_errs;
    uint32_t game_err_last;
    uint32_t pending, pending_last, probe_errs;
    uint64_t call_errs, call_err_logs;
    uint32_t call_err_last;
    char call_err_where[96];    // the call the last drained error came from
    char last_where[72];        // last draw/clear, for error attribution
    char err_where[72];         // the call an observed error is attributed to
} gl_counts;
static gl_counts gcn, gcn_prev;
static uint64_t g_frame_no;

static uint64_t g_presents, g_presents_sampled, g_presents_nonblack;
static uint64_t g_first_content_swap;
static struct timespec g_t0;
static int g_t0_set;
static uint32_t g_seen_px[16];
static uint64_t g_seen_at[16];
static int g_nseen;
static int g_prev_had_draws = -1, g_prev_nonblack = -1;
static double g_last_logged_t;

static double gl_now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    if (!g_t0_set) { g_t0 = t; g_t0_set = 1; }
    return (double)(t.tv_sec - g_t0.tv_sec) + (double)(t.tv_nsec - g_t0.tv_nsec) / 1e9;
}

// Round 146: at the first few draws, read the pixel the draw was supposed to
// paint and dump the fragment/vertex shader source of the program that drew it.
// "The frame is black" then becomes "this program, drawing this triangle, left
// this pixel black" - and the shader says whether black is what it computes.
static void gl_inspect_draw(void) {
    int prog = -1, linked = -1;
    if (p_glGetIntegerv) p_glGetIntegerv(0x8B8D, &prog);
    if (p_glGetProgramivFn && prog > 0) p_glGetProgramivFn(prog, 0x8B82, &linked);
    unsigned char c[4] = {0, 0, 0, 0};
    if (p_glReadPixels && p_glGetIntegerv) {
        int vp[4] = {0, 0, 0, 0};
        p_glGetIntegerv(0x0BA2, vp);
        if (vp[2] > 0 && vp[3] > 0)
            p_glReadPixels(vp[0] + vp[2] / 2, vp[1] + vp[3] / 2, 1, 1, 0x1908,
                           0x1401, c);
    }
    LOGE("gl draw inspect: prog=%d link-status=%d pixel-after-draw=%02x%02x%02x%02x",
         prog, linked, c[0], c[1], c[2], c[3]);
    // Round 147: what the blit actually samples. "Black" is either an empty
    // texture or a texture that was never bound; the size/format say which.
    if (p_glGetIntegerv) {
        int tex = -1, unit = -1, w = -1, h = -1, ifmt = -1;
        p_glGetIntegerv(0x8069, &tex);      // GL_TEXTURE_BINDING_2D
        p_glGetIntegerv(0x84E0, &unit);     // GL_ACTIVE_TEXTURE
        if (tex > 0 && p_glGetTexLevelParameteriv_fn) {
            p_glGetTexLevelParameteriv_fn(0x0DE1, 0, 0x1000, &w);   // WIDTH
            p_glGetTexLevelParameteriv_fn(0x0DE1, 0, 0x1001, &h);   // HEIGHT
            p_glGetTexLevelParameteriv_fn(0x0DE1, 0, 0x1003, &ifmt);  // INTERNAL_FORMAT
        }
        LOGE("gl draw inspect: sampled texture=%d unit=%#x level0=%dx%d "
             "internalformat=%#x", tex, (unsigned)unit, w, h, (unsigned)ifmt);
    }
    if (!p_glGetAttachedShadersFn || !p_glGetShaderSourceFn || prog <= 0) return;
    unsigned sh[8] = {0};
    int nsh = 0;
    p_glGetAttachedShadersFn(prog, 8, &nsh, sh);
    for (int i = 0; i < nsh && i < 4; i++) {
        int st = -1, slen = 0;
        if (p_glGetShaderivFn) p_glGetShaderivFn(sh[i], 0x8B81, &st);  // COMPILE_STATUS
        char src[512];
        memset(src, 0, sizeof src);
        p_glGetShaderSourceFn(sh[i], (int)sizeof src - 1, &slen, src);
        // One line, newlines folded, so the log stays grep-able.
        for (char *p = src; *p; p++)
            if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
        LOGE("gl draw inspect: shader %u compiled=%d source=\"%s\"", sh[i], st, src);
    }
}

// Round 147: what the buffer object looked like when glMapBufferRange refused
// it. Tracked from the calls the engine made (BindBuffer/BufferData) and
// queried from the driver at the failure, so "0x502" becomes a state, not a
// code.
static uint32_t g_buf_bound_target, g_buf_bound_name;
static uint32_t g_buf_data_target, g_buf_data_usage;
static int32_t g_buf_data_size;
static uint64_t g_buf_data_calls;
static uint64_t g_mapbuf_calls, g_mapbuf_errlogs, g_texsub_errlogs;
static uint64_t g_unmapbuf_calls, g_unmapbuf_logs;

// Which buffer the driver says is bound to a target (round 147). The staging
// slot is keyed by the buffer object, so the log has to name it too.
static unsigned gl_binding_pname(unsigned target) {
    switch (target) {
    case 0x8892u: return 0x8894u;   // ARRAY_BUFFER
    case 0x8893u: return 0x8895u;   // ELEMENT_ARRAY_BUFFER
    case 0x88EBu: return 0x88EDu;   // PIXEL_PACK_BUFFER
    case 0x88ECu: return 0x88EFu;   // PIXEL_UNPACK_BUFFER
    case 0x8A11u: return 0x8A28u;   // UNIFORM_BUFFER
    case 0x8C8Eu: return 0x8C8Fu;   // TRANSFORM_FEEDBACK_BUFFER
    case 0x8F36u: return 0x8F36u;   // COPY_READ_BUFFER
    case 0x8F37u: return 0x8F37u;   // COPY_WRITE_BUFFER
    case 0x90D2u: return 0x90D3u;   // SHADER_STORAGE_BUFFER
    default: return 0;
    }
}

static int gl_bound_buffer(unsigned target) {
    unsigned pname = gl_binding_pname(target);
    int v = -1;
    if (!pname || !p_glGetIntegerv) return -1;
    p_glGetIntegerv(pname, &v);
    return v;
}

// Called by emu.c's thunk dispatch for every `gl*` host call, after the driver
// returned: `ret` is what the driver's function returned (for glGetError, the
// error code the game itself will act on).
void gltrace_call(const char *name, const uint32_t *a, uint32_t ret) {
    if (!name || name[0] != 'g' || name[1] != 'l' || !name[2]) return;
    gl_load();
    gcn.calls++;
    int is_draw = 0;
    int is_texstore = 0, is_texsub = 0, is_mapbuf = 0, is_unmapbuf = 0;
    const char *n = name + 2;
    if (!strcmp(n, "DrawArrays") || !strcmp(n, "DrawArraysInstanced") ||
        !strcmp(n, "DrawArraysIndirect") ||
        !strcmp(n, "DrawArraysInstancedBaseInstance")) {
        gcn.draws++;
        gcn.draws_arrays++;
        is_draw = 1;
        if (strstr(n, "Instanc")) gcn.draws_inst++;
        snprintf(gcn.last_where, sizeof gcn.last_where,
                 "%s(mode=%u first=%d count=%d)", name, a[0], (int)a[1], (int)a[2]);
    } else if (!strncmp(n, "DrawElements", 12)) {
        gcn.draws++;
        gcn.draws_indexed++;
        is_draw = 1;
        if (strstr(n, "Instanc")) gcn.draws_inst++;
        snprintf(gcn.last_where, sizeof gcn.last_where,
                 "%s(mode=%u count=%d type=%#x)", name, a[0], (int)a[1], a[2]);
    } else if (!strcmp(n, "Clear")) {
        gcn.clears++;
        gcn.clear_mask = a[0];
        snprintf(gcn.last_where, sizeof gcn.last_where, "%s(mask=%#x)", name, a[0]);
    } else if (!strcmp(n, "ClearColor")) {
        memcpy(&gcn.clear_rgba[0], &a[0], 4);
        memcpy(&gcn.clear_rgba[1], &a[1], 4);
        memcpy(&gcn.clear_rgba[2], &a[2], 4);
        memcpy(&gcn.clear_rgba[3], &a[3], 4);
        gcn.clear_colors++;
    } else if (!strcmp(n, "UseProgram")) {
        gcn.progbinds++;
        gcn.prog_last = a[0];
        snprintf(gcn.last_where, sizeof gcn.last_where, "%s(%u)", name, a[0]);
    } else if (!strcmp(n, "BindTexture")) {
        gcn.texbinds++;
        gcn.tex_last = a[1];
    } else if (!strcmp(n, "BindFramebuffer")) {
        gcn.fbobinds++;
        gcn.fbo_target = a[0];
        gcn.fbo_last = a[1];
        snprintf(gcn.last_where, sizeof gcn.last_where, "%s(target=%#x fbo=%u)",
                 name, a[0], a[1]);
    } else if (!strcmp(n, "Viewport")) {
        gcn.viewports++;
        gcn.vp[0] = (int)a[0]; gcn.vp[1] = (int)a[1];
        gcn.vp[2] = (int)a[2]; gcn.vp[3] = (int)a[3];
    } else if (!strcmp(n, "VertexAttribPointer")) {
        gcn.vtxptr++;
    } else if (!strncmp(n, "BufferData", 10) || !strncmp(n, "BufferSubData", 13)) {
        gcn.bufferdata++;
        g_buf_data_target = a[0];
        g_buf_data_usage = a[3];
        g_buf_data_calls++;
        if (!strncmp(n, "BufferData", 10)) g_buf_data_size = (int32_t)a[1];
    } else if (!strcmp(n, "CompileShader")) {
        gcn.shaders++;
    } else if (!strcmp(n, "CreateProgram")) {
        gcn.programs++;
    } else if (!strcmp(n, "LinkProgram")) {
        gcn.links++;
    } else if (!strncmp(n, "TexImage2D", 10)) {
        gcn.teximg++;
    } else if (!strcmp(n, "TexStorage2D") || !strcmp(n, "TexStorage2DEXT")) {
        // Round 147: the call that allocates the immutable texture. Its 5th
        // argument (height) is a stack word, printed below.
        gcn.texstorage++;
        is_texstore = 1;
    } else if (!strcmp(n, "CompressedTexSubImage2D") ||
               !strcmp(n, "CompressedTexSubImage2DEXT")) {
        // Round 197: the engine uploads texels through the COMPRESSED entry
        // points, and the branches below only match the uncompressed names - so
        // the frame line printed `texst=2 teximg=0 texsub=0 texbytes=0` while
        // uploads were happening (round 196). Count them here.
        // CompressedTexSubImage2D(target, level, xoff, yoff, w, h, format,
        // imageSize, data): w/h/format/imageSize are the stack words 0..3.
        gcn.texsub++;
        is_texsub = 1;
        gcn.texbytes += (uint64_t)stack_word(3);
    } else if (!strcmp(n, "CompressedTexImage2D") ||
               !strcmp(n, "CompressedTexImage2DEXT")) {
        gcn.teximg++;
        gcn.texbytes += (uint64_t)stack_word(7);
    } else if (!strcmp(n, "TexSubImage2D") || !strcmp(n, "TexSubImage2DEXT")) {
        // Round 147: the call that actually uploads pixels. Nine arguments:
        // target/level/x/y in registers, width/height/format/type/pixels on the
        // stack (arg k at sp + 4k - 20, round 131).
        gcn.texsub++;
        is_texsub = 1;
        {
            int32_t w = (int32_t)stack_word(0), h = (int32_t)stack_word(1);
            if (w > 0 && h > 0) {
                unsigned bpp = 1;
                unsigned ty = stack_word(3);
                switch (ty) {
                case 0x1401: case 0x1400: case 0x1405: bpp = 2; break;  // u8/s8/u8-stencil
                case 0x1403: case 0x1402: case 0x1406: bpp = 2; break;  // u16/s16/float
                case 0x1404: case 0x140B: bpp = 4; break;               // i32/half
                case 0x8363: bpp = 4; break;                            // u32
                default: bpp = 4; break;
                }
                unsigned fmt = stack_word(2);
                unsigned ch = 1;
                if (fmt == 0x1908 || fmt == 0x1907 || fmt == 0x80E1) ch = 4;
                else if (fmt == 0x190A) ch = 4;
                else if (fmt == 0x8227) ch = 2;
                gcn.texbytes += (uint64_t)(uint32_t)w * (uint32_t)h * ch * bpp;
            }
        }
    } else if (!strcmp(n, "MapBufferRange") || !strcmp(n, "MapBufferRangeEXT")) {
        is_mapbuf = 1;
    } else if (!strcmp(n, "UnmapBuffer") || !strcmp(n, "UnmapBufferEXT") ||
               !strcmp(n, "UnmapBufferOES")) {
        is_unmapbuf = 1;
    } else if (!strcmp(n, "BindBuffer")) {
        g_buf_bound_target = a[0];
        g_buf_bound_name = a[1];
    } else if (!strcmp(n, "Enable") || !strcmp(n, "Disable")) {
        gcn.enables++;
    } else if (!strcmp(n, "GetError")) {
        // The game's own error probe: record the answer, change nothing.
        gcn.game_checks++;
        if (ret) {
            gcn.game_errs++;
            gcn.game_err_last = ret;
            snprintf(gcn.err_where, sizeof gcn.err_where, "%s",
                     gcn.last_where[0] ? gcn.last_where : "(no draw yet)");
        }
        return;
    }
    // Round 146: attribute the errors. Over 240 s the game's own glGetError is
    // never called (game-checks stays 0), so draining here cannot change
    // anything the game can observe - and it is the only way to say *which* call
    // fails, instead of "one 0x502 was waiting when the frame was presented".
    if (p_glGetErrorFn) {
        unsigned ge;
        int k = 0, last = 0;
        while (k < 4 && (ge = p_glGetErrorFn()) != 0) {
            gcn.call_errs++;
            gcn.call_err_last = ge;
            last = (int)ge;
            snprintf(gcn.call_err_where, sizeof gcn.call_err_where, "%s(%#x, "
                     "%#x, %#x, %#x)", name, a[0], a[1], a[2], a[3]);
            if (gcn.call_err_logs < 16) {
                gcn.call_err_logs++;
                LOGE("gl error #%llu: %s -> %#x (frame #%llu, gl call %llu)",
                     (unsigned long long)gcn.call_err_logs, gcn.call_err_where,
                     ge, (unsigned long long)g_frame_no,
                     (unsigned long long)gcn.calls);
            }
            k++;
        }
        if (is_draw && gcn.draws <= 12) {
            int cur = -1, fb = -1;
            if (p_glGetIntegerv) {
                p_glGetIntegerv(0x8B8D, &cur);    // GL_CURRENT_PROGRAM
                p_glGetIntegerv(0x8CA6, &fb);     // GL_FRAMEBUFFER_BINDING
            }
            LOGE("gl draw #%llu (frame #%llu): %s current-prog=%d fbo=%d "
                 "-> error after=%#x", (unsigned long long)gcn.draws,
                 (unsigned long long)g_frame_no, gcn.last_where, cur, fb, last);
            if (gcn.draws <= 3) gl_inspect_draw();
        }
        // Round 147: the three entry points the upload path goes through, with
        // every argument (the stack ones too) and, for the buffer map, the
        // buffer object's state at the moment the driver refused it.
        if (is_texstore) {
            int bound = -1;
            if (p_glGetIntegerv) p_glGetIntegerv(0x8069, &bound);  // BINDING_2D
            LOGE("gl texstorage (frame #%llu, call %llu): target=%#x levels=%d "
                 "internalformat=%#x width=%d height=%d | bound-tex-2d=%d -> "
                 "error=%#x", (unsigned long long)g_frame_no,
                 (unsigned long long)gcn.calls, a[0], (int)a[1], a[2], (int)a[3],
                 (int)stack_word(0), bound, last);
        }
        if (is_texsub && (gcn.texsub <= 8 ||
                          (last && g_texsub_errlogs < 12))) {
            if (last) g_texsub_errlogs++;
            LOGE("gl texsub (frame #%llu, call %llu): target=%#x level=%d "
                 "xoffset=%d yoffset=%d width=%d height=%d format=%#x type=%#x "
                 "pixels=%#x -> error=%#x", (unsigned long long)g_frame_no,
                 (unsigned long long)gcn.calls, a[0], (int)a[1], (int)a[2],
                 (int)a[3], (int)stack_word(0), (int)stack_word(1),
                 stack_word(2), stack_word(3), stack_word(4), last);
        }
        if (is_mapbuf) {
            g_mapbuf_calls++;
            if (g_mapbuf_calls <= 8 || (last && g_mapbuf_errlogs < 12)) {
                if (last) g_mapbuf_errlogs++;
                int size = -1, usage = -1, mapped = -1, st_errs = 0;
                int bound = gl_bound_buffer(a[0]);
                if (p_glGetBufferParameteriv_fn) {
                    p_glGetBufferParameteriv_fn(a[0], 0x8764 /*BUFFER_SIZE*/, &size);
                    p_glGetBufferParameteriv_fn(a[0], 0x8765 /*BUFFER_USAGE*/, &usage);
                    p_glGetBufferParameteriv_fn(a[0], 0x88BC /*BUFFER_MAPPED*/, &mapped);
                }
                if (p_glGetErrorFn)
                    while (st_errs < 4 && p_glGetErrorFn()) st_errs++;
                LOGE("gl mapbuf (frame #%llu, call %llu): target=%#x buffer=%d "
                     "offset=%d length=%d flags=%#x -> error=%#x | size=%d "
                     "usage=%#x mapped=%d queried-own-errors=%d", 
                     (unsigned long long)g_frame_no,
                     (unsigned long long)gcn.calls, a[0], bound, (int)a[1],
                     (int)a[2], a[3], last, size, (unsigned)usage, mapped, st_errs);
            }
        }
        if (is_unmapbuf) {
            g_unmapbuf_calls++;
            int bound = gl_bound_buffer(a[0]);
            int mapped = -1;
            if (p_glGetBufferParameteriv_fn)
                p_glGetBufferParameteriv_fn(a[0], 0x88BC /*BUFFER_MAPPED*/, &mapped);
            if (p_glGetErrorFn) while (p_glGetErrorFn()) { }
            if (g_unmapbuf_logs < 12 || last) {
                g_unmapbuf_logs++;
                LOGE("gl unmapbuf (frame #%llu, call %llu): target=%#x "
                     "buffer=%d -> returned=%u error=%#x mapped-after=%d",
                     (unsigned long long)g_frame_no,
                     (unsigned long long)gcn.calls, a[0], bound, ret, last,
                     mapped);
            }
        }
    }
    return;
}

typedef struct {
    int points, nonblack;
    uint32_t center, p1, p2;
    int block_nonblack, block_total;
} px_sample;

static void px_sample_now(px_sample *s) {
    memset(s, 0, sizeof *s);
    if (!p_glGetIntegerv || !p_glReadPixels) return;
    int vp[4] = {0, 0, 0, 0};
    p_glGetIntegerv(0x0BA2, vp);        // GL_VIEWPORT
    int w = vp[2], h = vp[3];
    if (w <= 0 || h <= 0) return;
    int cx = vp[0] + w / 2, cy = vp[1] + h / 2;
    unsigned char c[4];
    memset(c, 0, 4);
    p_glReadPixels(cx, cy, 1, 1, 0x1908, 0x1401, c);
    s->center = (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) |
                ((uint32_t)c[3] << 24);
    s->p1 = s->p2 = s->center;
    if (w > 8 && h > 8) {
        int x1 = vp[0] + w / 8, y1 = vp[1] + h / 8;
        int x2 = vp[0] + (w * 7) / 8, y2 = vp[1] + (h * 7) / 8;
        memset(c, 0, 4);
        p_glReadPixels(x1, y1, 1, 1, 0x1908, 0x1401, c);
        s->p1 = (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) |
                ((uint32_t)c[3] << 24);
        memset(c, 0, 4);
        p_glReadPixels(x2, y2, 1, 1, 0x1908, 0x1401, c);
        s->p2 = (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) |
                ((uint32_t)c[3] << 24);
    }
    s->points = 3;
    s->nonblack = (s->center & 0x00ffffff) != 0 || (s->p1 & 0x00ffffff) != 0 ||
                  (s->p2 & 0x00ffffff) != 0;
    // A 32x18 block over the centre, so "black" is not just the one pixel the
    // probe happened to hit.
    int bw = 32, bh = 18;
    if (bw > w) bw = w;
    if (bh > h) bh = h;
    static unsigned char blk[32 * 18 * 4];
    memset(blk, 0, sizeof blk);
    int bx = cx - bw / 2, by = cy - bh / 2;
    if (bx < vp[0]) bx = vp[0];
    if (by < vp[1]) by = vp[1];
    p_glReadPixels(bx, by, bw, bh, 0x1908, 0x1401, blk);
    s->block_total = bw * bh;
    for (int i = 0; i < bw * bh; i++)
        if (blk[i * 4] || blk[i * 4 + 1] || blk[i * 4 + 2]) s->block_nonblack++;
}

// Print one line per (interesting) presented frame. Runs before the driver swap,
// on the thread that has the context current, so it reads the buffer that is
// about to be presented.
static void gl_frame_report(uint64_t n) {
    gl_load();
    double t = gl_now_s();
    g_presents++;
    g_frame_no = n;

    // --- probe hygiene: report what was already pending, then start clean ---
    uint32_t pre[8];
    int npre = 0;
    if (p_glGetErrorFn)
        while (npre < 8 && (pre[npre] = p_glGetErrorFn()) != 0) {
            gcn.pending++;
            gcn.pending_last = pre[npre];
            npre++;
        }
    int dfb = -1, rfb = -1, fbob = -1, prog = -1, tex = -1, active = -1;
    int mask = -1, blend = -1, depth = -1, scissor = -1, cull = -1;
    int srcrgb = -1, dstrgb = -1;
    int scbox[4] = {0, 0, 0, 0};
    // GL_COLOR_WRITEMASK is four booleans, so it needs four ints of storage: the
    // first version of this probe passed one int and the driver wrote 16 bytes
    // over the neighbouring locals.
    int wmask[4] = {-1, -1, -1, -1};
    if (p_glGetIntegerv) {
        // 0x8CA6 is GL_FRAMEBUFFER_BINDING / GL_DRAW_FRAMEBUFFER_BINDING in both
        // GLES2 and GLES3. The first version of this probe asked for 0x8D56,
        // which is a different pname (it answered 2111 while the draw/read
        // bindings both said 0), so the number is printed with its pname.
        p_glGetIntegerv(0x8CA6, &fbob);     // GL_FRAMEBUFFER_BINDING
        if (g_gl_major >= 3) {
            p_glGetIntegerv(0x8CA6, &dfb);  // GL_DRAW_FRAMEBUFFER_BINDING
            p_glGetIntegerv(0x8CAA, &rfb);  // GL_READ_FRAMEBUFFER_BINDING
        } else {
            dfb = rfb = fbob;               // GLES2 has a single binding
        }
        p_glGetIntegerv(0x8B8D, &prog);     // GL_CURRENT_PROGRAM
        p_glGetIntegerv(0x84E0, &active);   // GL_ACTIVE_TEXTURE
        p_glGetIntegerv(0x8069, &tex);      // GL_TEXTURE_BINDING_2D
        p_glGetIntegerv(0x0C23, wmask);     // GL_COLOR_WRITEMASK (4 values)
        mask = wmask[0];
        p_glGetIntegerv(0x0BE2, &blend);    // GL_BLEND
        p_glGetIntegerv(0x80C9, &srcrgb);   // GL_BLEND_SRC_RGB
        p_glGetIntegerv(0x80C8, &dstrgb);   // GL_BLEND_DST_RGB
        p_glGetIntegerv(0x0B71, &depth);    // GL_DEPTH_TEST
        p_glGetIntegerv(0x0C11, &scissor);  // GL_SCISSOR_TEST
        p_glGetIntegerv(0x0C10, scbox);     // GL_SCISSOR_BOX
        p_glGetIntegerv(0x0B44, &cull);     // GL_CULL_FACE
    }
    px_sample s;
    px_sample_now(&s);
    uint32_t pst[8];
    int npst = 0;
    if (p_glGetErrorFn)
        while (npst < 8 && (pst[npst] = p_glGetErrorFn()) != 0) {
            gcn.probe_errs++;
            npst++;
        }
    g_presents_sampled++;
    if (s.nonblack || s.block_nonblack) {
        g_presents_nonblack++;
        if (!g_first_content_swap) g_first_content_swap = n;
    }
    // Distinct centre values: the first time a pixel differs from every value
    // seen before is the measurement "content appeared/changed at frame N".
    int is_new = 0;
    if (s.points) {
        is_new = 1;
        for (int i = 0; i < g_nseen; i++)
            if (g_seen_px[i] == s.center) { is_new = 0; break; }
        if (is_new && g_nseen < 16) {
            g_seen_px[g_nseen] = s.center;
            g_seen_at[g_nseen] = n;
            g_nseen++;
        }
    }

    uint64_t d_draws = gcn.draws - gcn_prev.draws;
    uint64_t d_arrays = gcn.draws_arrays - gcn_prev.draws_arrays;
    uint64_t d_indexed = gcn.draws_indexed - gcn_prev.draws_indexed;
    uint64_t d_inst = gcn.draws_inst - gcn_prev.draws_inst;
    uint64_t d_clears = gcn.clears - gcn_prev.clears;
    uint64_t d_prog = gcn.progbinds - gcn_prev.progbinds;
    uint64_t d_tex = gcn.texbinds - gcn_prev.texbinds;
    uint64_t d_fbo = gcn.fbobinds - gcn_prev.fbobinds;
    uint64_t d_calls = gcn.calls - gcn_prev.calls;
    uint64_t d_vtx = gcn.vtxptr - gcn_prev.vtxptr;
    uint64_t d_buf = gcn.bufferdata - gcn_prev.bufferdata;
    uint64_t d_sh = gcn.shaders - gcn_prev.shaders;
    uint64_t d_pr = gcn.programs - gcn_prev.programs;
    uint64_t d_lk = gcn.links - gcn_prev.links;
    uint64_t d_tex_img = gcn.teximg - gcn_prev.teximg;
    uint64_t d_tex_sub = gcn.texsub - gcn_prev.texsub;
    uint64_t d_tex_st = gcn.texstorage - gcn_prev.texstorage;
    uint64_t d_tex_bytes = gcn.texbytes - gcn_prev.texbytes;
    uint64_t d_game_chk = gcn.game_checks - gcn_prev.game_checks;
    uint64_t d_game_err = gcn.game_errs - gcn_prev.game_errs;
    uint64_t d_pending = gcn.pending - gcn_prev.pending;
    uint64_t d_probe = gcn.probe_errs - gcn_prev.probe_errs;
    uint64_t d_call_err = gcn.call_errs - gcn_prev.call_errs;

    int changed = (d_draws != 0) != (g_prev_had_draws == 1) ||
                  s.block_nonblack != g_prev_nonblack;
    int log_it = n <= 20 || changed || (n % 30) == 0 ||
                 (t - g_last_logged_t) >= 10.0;
    if (log_it) {
        g_last_logged_t = t;
        g_prev_had_draws = d_draws != 0;
        g_prev_nonblack = s.block_nonblack;
        LOGE("gl frame #%llu t=%.2fs: gl-calls=%llu draws=%llu (arrays=%llu "
             "indexed=%llu instanced=%llu) [%s] clears=%llu clearcolor=%.3f,"
             "%.3f,%.3f,%.3f mask=%#x | prog created=%llu linked=%llu binds=%llu "
             "last=%u current=%d | tex binds=%llu last=%u unit=%#x | fbo "
             "binds=%llu last=%u bound=%d draw=%d read=%d | vp=%d,%d %dx%d | "
             "vtxptr=%llu bufs=%llu teximg=%llu texsub=%llu texst=%llu "
             "texbytes=%llu | errs game-checked=%llu "
             "game-err=%llu pending=%llu probe=%llu call-err=%llu last=%#x at "
             "[%s] | px centre=%08x p1=%08x p2=%08x block=%d/%d nonblack=%d",
             (unsigned long long)n, t, (unsigned long long)d_calls,
             (unsigned long long)d_draws, (unsigned long long)d_arrays,
             (unsigned long long)d_indexed, (unsigned long long)d_inst,
             gcn.last_where[0] ? gcn.last_where : "-",
             (unsigned long long)d_clears, gcn.clear_rgba[0], gcn.clear_rgba[1],
             gcn.clear_rgba[2], gcn.clear_rgba[3],
             (unsigned)gcn.clear_mask, (unsigned long long)d_pr,
             (unsigned long long)d_lk, (unsigned long long)d_prog,
             (unsigned)gcn.prog_last, prog, (unsigned long long)d_tex,
             (unsigned)gcn.tex_last, (unsigned)active, (unsigned long long)d_fbo,
             (unsigned)gcn.fbo_last, fbob, dfb, rfb, gcn.vp[0], gcn.vp[1],
             gcn.vp[2], gcn.vp[3], (unsigned long long)d_vtx,
             (unsigned long long)d_buf, (unsigned long long)d_tex_img,
             (unsigned long long)d_tex_sub, (unsigned long long)d_tex_st,
             (unsigned long long)d_tex_bytes,
             (unsigned long long)d_game_chk, (unsigned long long)d_game_err,
             (unsigned long long)d_pending, (unsigned long long)d_probe,
             (unsigned long long)d_call_err,
             (unsigned)gcn.game_err_last,
             gcn.err_where[0] ? gcn.err_where : "-", s.center, s.p1, s.p2,
             s.block_nonblack, s.block_total, s.nonblack);
        if (d_call_err)
            LOGE("gl frame #%llu errors: the driver raised %llu error(s) on the "
                 "game's calls, last=%#x from %s", (unsigned long long)n,
                 (unsigned long long)d_call_err, (unsigned)gcn.call_err_last,
                 gcn.call_err_where[0] ? gcn.call_err_where : "?");
            LOGE("gl frame #%llu errors: game-err=%llu last=%#x (its own "
                 "glGetError) | pending=%llu (drained, last=%#x) | probe=%llu | "
                 "state mask=%#x blend=%d(%#x/%#x) depth=%d scissor=%d box="
                 "%d,%d %dx%d cull=%d",
                 (unsigned long long)n, (unsigned long long)d_game_err,
                 (unsigned)gcn.game_err_last, (unsigned long long)d_pending,
                 (unsigned)gcn.pending_last, (unsigned long long)d_probe,
                 (unsigned)mask, blend, (unsigned)srcrgb, (unsigned)dstrgb,
                 depth, scissor, scbox[0], scbox[1], scbox[2], scbox[3], cull);
    }
    if (npst > 0 && gcn.probe_errs <= 8) {
        char codes[64] = "";
        int off = 0;
        for (int i = 0; i < npst && off < (int)sizeof codes - 8; i++)
            off += snprintf(codes + off, sizeof codes - off, " %#x", pst[i]);
        LOGE("gl frame #%llu: THE PROBE ITSELF raised%s - the sample above is "
             "suspect (probe pnames/version=%d)", (unsigned long long)n, codes,
             g_gl_major);
    }
    if (is_new && s.points)
        LOGE("gl frame #%llu t=%.2fs: FIRST-SEEN centre pixel %08x (seen %d "
             "distinct so far; block=%d/%d)", (unsigned long long)n, t,
             s.center, g_nseen, s.block_nonblack, s.block_total);
    if (s.nonblack && g_presents_nonblack == 1)
        LOGE("gl frame #%llu t=%.2fs: CONTENT for the first time - centre=%08x "
             "block=%d/%d nonblack", (unsigned long long)n, t, s.center,
             s.block_nonblack, s.block_total);
    memcpy(&gcn_prev, &gcn, sizeof gcn);
}

// ---------------------------------------------------------------------------
// Round 147: internal-format fallback for glTexStorage2D.
//
// The host driver here is the emulator's goldfish GLES2 encoder
// (emuglGLESv2_enc). It rejects GL_R16 (0x822A) outright:
//
//     W/emuglGLESv2_enc: error internal format: 0x822a is invalid
//     E/emuglGLESv2_enc: ...s_glTexStorage2D:4478 GL error 0x500 condition
//     [!GLESv2Validation::pixelInternalFormat(internalformat) && ...]
//
// 0x822A is not an OpenGL ES 3.0 core sized internal format at all: it is
// GL_R16_EXT from EXT_texture_norm16 (the ES3 core list has R8 0x8229, R16F
// 0x822D, R32F 0x822E but no normalized R16). So the driver is right to refuse
// it and the *portable* thing to do is what a driver without the extension
// would force any engine to do: substitute a format that exists.
//
// The substitution does not touch the engine's data path. Every substitute is a
// single-channel (or same-channel) normalized/float format, and the client
// format/type the engine uploads with (GL_RED / GL_UNSIGNED_SHORT) is a legal
// combination for all of them - the driver converts the u16 values to the
// internal precision exactly as it would for R16. R16F is preferred (16-bit,
// ES3 core); R8 is the documented fallback (8-bit precision, logged).
//
// The engine's own error state is not disturbed: round 146 measured that the
// game never calls glGetError itself (game-checked=0 over 180 s), and the error
// this handler drains is the one its own call just made.
// ---------------------------------------------------------------------------
static const struct { unsigned req, sub[2]; } kFmtSubs[] = {
    {0x822Au, {0x822Du, 0x8229u}},   // R16    -> R16F, R8
    {0x822Cu, {0x822Fu, 0x822Bu}},   // RG16   -> RG16F, RG8
    {0x8054u, {0x881Bu, 0x8051u}},   // RGB16  -> RGB16F, RGB8
    {0x805Bu, {0x881Au, 0x8058u}},   // RGBA16 -> RGBA16F, RGBA8
};
static unsigned g_fmt_req, g_fmt_use;
static int g_fmt_logged, g_fmt_driver_dumped;

// What the driver accepts as an immutable-storage internal format, asked on a
// scratch texture of the same shape, so the answer is about the format and not
// about the engine's texture. The scratch binding is restored.
static void gl_fmt_probe(int levels, int w, int h) {
    if (!p_glGenTextures_fn || !p_glBindTexture_fn || !p_glTexStorage2D_fn ||
        !p_glGetErrorFn || !p_glDeleteTextures_fn || !p_glGetIntegerv)
        return;
    unsigned prev = 0;
    p_glGetIntegerv(0x8069, (int *)&prev);        // GL_TEXTURE_BINDING_2D
    unsigned names[14];
    const char *label[14] = {
        "R8", "R16", "RG8", "RG16", "R16F", "R32F", "RG16F", "RGB8",
        "RGB16", "RGBA8", "RGBA16", "RGBA16F", "R8_SNORM", "R16UI"};
    unsigned fmt[14] = {
        0x8229u, 0x822Au, 0x822Bu, 0x822Cu, 0x822Du, 0x822Eu, 0x822Fu, 0x8051u,
        0x8054u, 0x8058u, 0x805Bu, 0x881Au, 0x8F94u, 0x8234u};
    p_glGenTextures_fn(14, names);
    while (p_glGetErrorFn()) { }
    for (int i = 0; i < 14; i++) {
        p_glBindTexture_fn(0x0DE1, names[i]);
        p_glTexStorage2D_fn(0x0DE1, levels, fmt[i], w, h);
        unsigned err = p_glGetErrorFn();
        LOGE("gl fmts: %-8s %#06x -> %#x%s", label[i], fmt[i], err,
             err ? "" : "  (accepted)");
    }
    p_glBindTexture_fn(0x0DE1, prev);
    p_glDeleteTextures_fn(14, names);
    while (p_glGetErrorFn()) { }
}

// One line about the driver itself, so "the host rejects 0x822A" is a fact with
// a version and an extension list next to it.
static void gl_driver_dump(void) {
    if (g_fmt_driver_dumped) return;
    g_fmt_driver_dumped = 1;
    const char *ver = p_glGetStringFn ? (const char *)p_glGetStringFn(0x1F02) : 0;
    const char *ven = p_glGetStringFn ? (const char *)p_glGetStringFn(0x1F00) : 0;
    const char *ren = p_glGetStringFn ? (const char *)p_glGetStringFn(0x1F01) : 0;
    int n = 0;
    if (p_glGetIntegerv) p_glGetIntegerv(0x821D, &n);   // GL_NUM_EXTENSIONS
    int norm16 = -1;
    for (int i = 0; i < n && i < 400; i++) {
        const char *e = p_glGetStringiFn ? (const char *)p_glGetStringiFn(0x1F03, (unsigned)i) : 0;
        if (e && strstr(e, "norm16")) norm16 = i;
    }
    int found = 0;
    if (p_glGetStringFn && n <= 0) {
        // GLES2 driver: one space-separated string. Look for norm16 in it.
        const char *all = (const char *)p_glGetStringFn(0x1F03);
        if (all && strstr(all, "norm16")) found = 1;
    }
    LOGE("gl driver: version=\"%s\" vendor=\"%s\" renderer=\"%s\" | "
         "num_extensions=%d EXT_texture_norm16=%s", ver ? ver : "?",
         ven ? ven : "?", ren ? ren : "?", n,
         norm16 >= 0 || found ? "present" : "absent");
    if (n > 0 && n <= 400 && p_glGetStringiFn) {
        // Print the extension names that matter for the formats in question;
        // the whole list goes to the log as one record so a later round can
        // grep it without a second run.
        char buf[512];
        int off = 0;
        for (int i = 0; i < n; i++) {
            const char *e = (const char *)p_glGetStringiFn(0x1F03, (unsigned)i);
            if (!e) continue;
            int l = (int)strlen(e);
            if (off + l + 2 >= (int)sizeof buf) {
                buf[off] = 0;
                LOGE("gl ext: %s", buf);
                off = 0;
            }
            off += snprintf(buf + off, sizeof buf - (size_t)off, "%s ", e);
        }
        if (off) { buf[off] = 0; LOGE("gl ext: %s", buf); }
    }
}

static uint32_t h_glTexStorage2D_fmt(emu *e) {
    (void)e;
    gl_load();
    if (!p_glTexStorage2D_fn || !p_glGetErrorFn) {
        static int once;
        if (!once) { once = 1; LOGE("glTexStorage2D: host function not resolved"); }
        return 0;
    }
    unsigned target = A0;
    int levels = (int)A1;
    unsigned fmt = A2;
    int w = (int)A3, h = (int)stack_word(0);
    // Errors already pending belong to earlier calls; keep the books straight by
    // counting them here instead of letting them be attributed to this one.
    unsigned pre;
    while ((pre = p_glGetErrorFn()) != 0) {
        gcn.call_errs++;
        gcn.call_err_last = pre;
    }
    p_glTexStorage2D_fn(target, levels, fmt, w, h);
    uint32_t err = p_glGetErrorFn();
    if (!err) return 0;
    if (err != 0x500u || target != 0x0DE1u) return 0;   // only 2D INVALID_ENUM
    gl_driver_dump();
    if (g_fmt_req != fmt) { gl_fmt_probe(levels, w, h); g_fmt_req = fmt; }
    // Pick the substitute on the driver itself, one candidate at a time.
    unsigned use = 0;
    for (size_t i = 0; i < sizeof kFmtSubs / sizeof kFmtSubs[0] && !use; i++) {
        if (kFmtSubs[i].req != fmt) continue;
        for (int k = 0; k < 2 && kFmtSubs[i].sub[k]; k++) {
            p_glTexStorage2D_fn(target, levels, kFmtSubs[i].sub[k], w, h);
            if (!p_glGetErrorFn()) { use = kFmtSubs[i].sub[k]; break; }
        }
    }
    if (!use) {
        if (!g_fmt_logged) {
            g_fmt_logged = 1;
            LOGE("gl texstorage: internalformat=%#x rejected by the driver "
                 "(0x500) and no documented substitute is accepted - the "
                 "texture stays empty", fmt);
        }
        return 0;
    }
    if (g_fmt_use != use || !g_fmt_logged) {
        g_fmt_logged = 1;
        g_fmt_use = use;
        LOGE("gl texstorage substitute: internalformat %#x -> %#x "
             "(levels=%d %dx%d) accepted; the engine's client format/type are "
             "unchanged, so its uploads convert identically", fmt, use, levels,
             w, h);
    }
    return 0;
}

static uint32_t h_eglSwapBuffers(emu *e) {
    (void)e;
    uint32_t err = 0;
    egl_swaps_++;
    if (egl_prepare(&spec_eglSwapBuffers, &err)) return err;
    // Round 145: resolve on this path too. Every earlier entry happened to run
    // through eglGetDisplay/eglGetProcAddress, so the table was already loaded,
    // but a present that depends on another entry point having run first is a
    // trap and this is the function that must not have one.
    load_libs();
    if (!egl.SwapBuffers) {
        egl_swap_null_++;
        LOGE("eglSwapBuffers #%llu: the host function is NULL (libEGL.so was "
             "loaded but exports no eglSwapBuffers); returning 0 without "
             "calling the driver", (unsigned long long)egl_swaps_);
        return 0;
    }
    int live = surf_state(egl_arg[1]);
    // Count what the game did since the previous present and read the buffer it
    // is about to present (round 146).
    gl_frame_report(egl_swaps_);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = egl.SwapBuffers(egl_arg[0], egl_arg[1]);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long us = (long)((t1.tv_sec - t0.tv_sec) * 1000000L +
                     (t1.tv_nsec - t0.tv_nsec) / 1000L);
    if (us < 0) us = 0;
    uint32_t ge = 0;
    // Read the error only after a failure: eglGetError() consumes it, so a
    // successful swap must not be made to look like it cleared the guest's.
    if (!r && egl.GetError) ge = (uint32_t)egl.GetError();
    int changed = !egl_swap_have_last_ || (uint32_t)r != egl_swap_last_ret_;
    if (r) egl_swap_ok_++; else egl_swap_fail_++;
    egl_swap_last_ret_ = (uint32_t)r;
    if (!r) egl_swap_last_err_ = ge;
    // The first calls carry the measurement; after that only a changed result,
    // a failure or a sparse heartbeat gets a line, so a 60 Hz present path
    // cannot flood a 180 s capture.
    if (egl_swap_logs_ < 12 || changed || !r || (egl_swaps_ % 60) == 0) {
        egl_swap_logs_++;
        LOGE("eglSwapBuffers #%llu: display=%p surface=%p (guest %#x, %s) -> "
             "%d (%s) err=%#x took=%ld us | ok=%llu fail=%llu",
             (unsigned long long)egl_swaps_, egl_arg[0], egl_arg[1],
             (unsigned)GCPU->arg[1],
             live == 1 ? "live window surface" : live == -1
                 ? "DESTROYED surface" : "surface not created here",
             r, r ? "EGL_TRUE" : "EGL_FALSE", ge, us,
             (unsigned long long)egl_swap_ok_,
             (unsigned long long)egl_swap_fail_);
    }
    egl_swap_have_last_ = 1;
    return (uint32_t)r;
}

static uint32_t h_eglSwapInterval(emu *e) {
    (void)e;
    uint32_t err = 0;
    if (egl_prepare(&spec_eglSwapInterval, &err)) return err;
    return egl.SwapInterval ? (uint32_t)egl.SwapInterval(egl_arg[0], (int)A1) : 0;
}

void egl_stats(uint64_t *v) {
    if (!v) return;
    v[0] = egl_calls_;
    v[1] = egl_rejects_;
    v[2] = h2g_minted_;
    v[3] = g2h_ok_;
    v[4] = g2h_unknown_;
    v[5] = h2g_full_;
    v[6] = egl_swaps_;
    v[7] = egl_swap_null_;
    // Round 145: the driver's side of the present path.
    v[8] = egl_swap_ok_;
    v[9] = egl_swap_fail_;
    v[10] = egl_win_created_;
    v[11] = egl_win_destroyed_;
    v[12] = egl_swap_last_ret_;
    v[13] = egl_swap_last_err_;
    // Round 146: how much of what was presented had a picture in it.
    v[14] = g_presents;
    v[15] = g_presents_sampled;
    v[16] = g_presents_nonblack;
    v[17] = g_first_content_swap;
    v[18] = gcn.draws;
    v[19] = gcn.clears;
    v[20] = gcn.calls;
    v[21] = gcn.game_errs;
    // Round 147: the upload path - texture storage calls, subimage calls, bytes,
    // and the substitution the driver forced on us.
    v[22] = gcn.texstorage;
    v[23] = gcn.texsub;
    v[24] = gcn.texbytes;
    v[25] = g_fmt_use;
}

// Round 132: eglGetProcAddress is a capability query, not a name-to-thunk
// shortcut.  Keep counters for every request, and for a name that is outside
// our table log it once and return 0 so the guest sees "not available" instead
// of a silent zero-returning thunk.  (The audit counted 264 GL resolver names;
// the cap matches that surface with room for EGL extensions.)
#define PROC_UNSUP_MAX 1024
static char proc_unsup_[PROC_UNSUP_MAX][56];
static int n_proc_unsup_;
static uint64_t proc_requests_, proc_supported_, proc_unsupported_;

static void note_proc(emu *e, const char *name) {
    uint32_t p = (uint32_t)(uintptr_t)name;
    if (p < EMU_ARENA_BASE || p >= EMU_ARENA_BASE + e->arena_size) return;
    for (int i = 0; i < 64; i++) {
        char ch = name[i];
        if (!ch) break;
        if (ch < 32 || ch > 126 || i == 63) return;
    }
    // Round 132: 264 GL names plus EGL extensions; the old 192 cap would hide
    // the tail of the very surface this round generated.
    static char seen[1024][56];
    static int nseen;
    for (int i = 0; i < nseen; i++)
        if (!strcmp(seen[i], name)) return;
    if (nseen >= 1024) return;
    snprintf(seen[nseen], sizeof seen[0], "%.55s", name);
    nseen++;
    LOGE("gl proc requested: %s", name);
}

static uint32_t h_eglGetProcAddress(emu *e) {
    uint32_t err = 0;
    if (egl_prepare(&spec_eglGetProcAddress, &err)) return err;
    const char *name = (const char *)(uintptr_t)A0;
    if (!name) return 0;
    load_libs();
    note_proc(e, name);
    proc_requests_++;
    host_fn fn = gl_lookup(name);
    if (!fn) {
        proc_unsupported_++;
        for (int i = 0; i < n_proc_unsup_; i++)
            if (!strcmp(proc_unsup_[i], name)) return 0;
        if (n_proc_unsup_ < PROC_UNSUP_MAX) {
            snprintf(proc_unsup_[n_proc_unsup_], sizeof proc_unsup_[0], "%.55s",
                     name);
            n_proc_unsup_++;
            LOGE("gl proc unsupported: %s", name);
        }
        return 0;
    }
    proc_supported_++;
    LOGI("eglGetProcAddress(\"%s\")", name);
    return thunk_get(&e->thunks, name);
}

// Round 132: one line per dump so the unsupported surface is a number, not a
// reading of the log.  v = requests, supported, unsupported calls, distinct.
void egl_proc_stats(uint64_t *v) {
    if (!v) return;
    v[0] = proc_requests_;
    v[1] = proc_supported_;
    v[2] = proc_unsupported_;
    v[3] = (uint64_t)n_proc_unsup_;
}

// --- dispatch -------------------------------------------------------------

// Round 115: every EGL entry declares its handle arguments and handle return in
// the table (the egl_spec), next to the handler that must consume them through
// egl_arg[]. gl_lookup() reports an EGL entry with no spec instead of letting it
// run untranslated, so a new entry point cannot silently skip the layer.
static const struct {
    const char *name;
    host_fn fn;
    egl_spec *spec;
} kGLBindings[] = {
    {"eglGetDisplay", h_eglGetDisplay, &spec_eglGetDisplay},
    {"eglInitialize", h_eglInitialize, &spec_eglInitialize},
    {"eglTerminate", h_eglTerminate, &spec_eglTerminate},
    {"eglChooseConfig", h_eglChooseConfig, &spec_eglChooseConfig},
    {"eglGetConfigs", h_eglGetConfigs, &spec_eglGetConfigs},
    {"eglGetConfigAttrib", h_eglGetConfigAttrib, &spec_eglGetConfigAttrib},
    {"eglCreateWindowSurface", h_eglCreateWindowSurface, &spec_eglCreateWindowSurface},
    {"eglCreatePbufferSurface", h_eglCreatePbufferSurface, &spec_eglCreatePbufferSurface},
    {"eglDestroySurface", h_eglDestroySurface, &spec_eglDestroySurface},
    {"eglCreateContext", h_eglCreateContext, &spec_eglCreateContext},
    {"eglDestroyContext", h_eglDestroyContext, &spec_eglDestroyContext},
    {"eglMakeCurrent", h_eglMakeCurrent, &spec_eglMakeCurrent},
    {"eglGetCurrentContext", h_eglGetCurrentContext, &spec_eglGetCurrentContext},
    {"eglGetCurrentSurface", h_eglGetCurrentSurface, &spec_eglGetCurrentSurface},
    {"eglGetError", h_eglGetError, &spec_eglGetError},
    {"eglGetProcAddress", h_eglGetProcAddress, &spec_eglGetProcAddress},
    {"eglQueryString", h_eglQueryString, &spec_eglQueryString},
    {"eglQuerySurface", h_eglQuerySurface, &spec_eglQuerySurface},
    {"eglSwapBuffers", h_eglSwapBuffers, &spec_eglSwapBuffers},
    {"eglSwapInterval", h_eglSwapInterval, &spec_eglSwapInterval},
    // Round 147: not an EGL entry - the one GL entry whose handler is
    // hand-written here instead of in the generated gles_gen.c, because it has
    // to retry the call with a substitute internal format. It is consulted
    // first, so the generated table's entry for the same name is never used.
    {"glTexStorage2D", h_glTexStorage2D_fmt, 0},
};

// Round 132: the 264 gl* handlers live in the generated gles_gen.c and are
// resolved once per thunk on first call (see host_call's cache), so this
// function is not on the steady-state path for GL.
host_fn gl_lookup(const char *name) {
    for (size_t i = 0; i < sizeof kGLBindings / sizeof kGLBindings[0]; i++) {
        if (!strcmp(kGLBindings[i].name, name)) {
            if (!strncmp(name, "egl", 3) && !kGLBindings[i].spec) {
                static char warned[16][56];
                static int nwarned;
                for (int k = 0; k < nwarned; k++)
                    if (!strcmp(warned[k], name)) return kGLBindings[i].fn;
                if (nwarned < 16)
                    snprintf(warned[nwarned++], sizeof warned[0], "%.55s", name);
                LOGE("egl %s has no egl_spec: handle translation would be "
                     "skipped", name);
            }
            return kGLBindings[i].fn;
        }
    }
    return gles_gen_lookup(name);
}
