// A 32-bit ARM library that talks to EGL through the runtime's thunks.
//
// If this returns a vendor string, the whole path works: guest -> import thunk
// -> host wrapper -> real libEGL on the device.

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef int EGLint;
typedef unsigned int EGLBoolean;

#define EGL_DEFAULT_DISPLAY ((void *)0)
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054

extern EGLDisplay eglGetDisplay(void *display_id);
extern EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor);
extern const char *eglQueryString(EGLDisplay dpy, EGLint name);
extern EGLint eglGetError(void);

static int g_ok;
static int g_major, g_minor;
static unsigned int g_display, g_error;

// Returns 1 when EGL initialised; the strings are read back by the host.
int guest_egl_probe(void) {
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    g_display = (unsigned int)(unsigned long)dpy;
    if (!dpy) {
        g_error = (unsigned int)eglGetError();
        return 0;
    }
    g_ok = eglInitialize(dpy, &g_major, &g_minor) ? 1 : 0;
    if (!g_ok) g_error = (unsigned int)eglGetError();
    return g_ok;
}

const char *guest_egl_vendor(void) {
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    return eglQueryString(dpy, EGL_VENDOR);
}

const char *guest_egl_version(void) {
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    return eglQueryString(dpy, EGL_VERSION);
}

int guest_egl_major(void) { return g_major; }
int guest_egl_minor(void) { return g_minor; }
unsigned int guest_egl_display(void) { return g_display; }
unsigned int guest_egl_error(void) { return g_error; }
