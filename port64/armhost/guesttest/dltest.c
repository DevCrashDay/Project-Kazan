// A tiny 32-bit ARM library that exercises the guest's dlopen/dlsym.
// Built for armeabi-v7a and loaded by the runtime, so the *guest* makes the
// call and the host has to satisfy it.

#include <dlfcn.h>

// Returns 0 when dlopen failed, 1 when the library and symbol were found,
// 2 when the library loaded but the symbol is missing.
int guest_dlopen_test(const char *path) {
    void *handle = dlopen(path, 1 /*RTLD_LAZY*/);
    if (!handle) return 0;
    void *sym = dlsym(handle, "JNI_OnLoad");
    return sym ? 1 : 2;
}

const char *guest_dlopen_error(void) {
    const char *e = dlerror();
    return e ? e : "";
}
