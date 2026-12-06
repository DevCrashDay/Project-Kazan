// dltest_main - call a 32-bit ARM guest library that itself calls dlopen.
//
//   argv[1] = the guest test library (libdltest.so, armeabi-v7a)
//   argv[2] = the library the guest should dlopen (libunity.so)

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#include "emu.h"

static uint32_t guest_string(emu *e, const char *s) {
    size_t n = strlen(s) + 1;
    uint32_t p = emu_alloc(e, (uint32_t)n);
    memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 3) { printf("usage: dltest <libdltest.so> <target.so>\n"); return 1; }

    emu e;
    if (emu_init(&e, getenv("ARMHOST_TRACE") != 0) != 0) return 1;

    char libdir[400];
    snprintf(libdir, sizeof libdir, "%s", argv[2]);
    char *slash = strrchr(libdir, '/');
    if (slash) *slash = 0;
    emu_set_libdir(&e, libdir);

    if (!emu_load(&e, argv[1])) return 1;
    emu_run_ctors(&e, &e.mods[e.nmods - 1]);
    printf("guest test library at %#x\n", e.mods[e.nmods - 1].base);

    uint32_t fn = emu_sym(&e, "guest_dlopen_test");
    if (!fn) { printf("guest_dlopen_test not exported\n"); return 1; }

    uint32_t arg = guest_string(&e, argv[2]);
    uint32_t r = emu_call(&e, fn, &arg, 1);
    printf("guest dlopen(\"%s\") -> %u  %s\n", argv[2], r,
           r == 1 ? "(loaded, symbol found)"
                  : r == 2 ? "(loaded, symbol MISSING)"
                           : "(FAILED)");
    printf("modules loaded: %d\n", e.nmods);

    if (e.nmods > 1) {
        printf("second module at %#x\n", e.mods[1].base);
        uint32_t onload = emu_sym(&e, "JNI_OnLoad");
        printf("JNI_OnLoad resolves to %#x\n", onload);
    }

    emu_fini(&e);
    printf("\nDLTEST_DONE\n");
    return r == 1 ? 0 : 1;
}
