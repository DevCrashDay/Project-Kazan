// unitest - drive Unity's own loader inside the C runtime.
//
//   libmain -> constructors -> JNI_OnLoad -> NativeLoader.load("libunity.so")
//           -> guest dlopen() -> libunity constructors -> libunity JNI_OnLoad
//
// This is the real startup seam: the guest loads its next library through its
// own dlopen, which the runtime resolves against the extracted guest files.

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include "emu.h"
#include "armjni.h"

static void on_alarm(int sig) { (void)sig; abort(); }

static uint32_t guest_string(emu *e, const char *s) {
    size_t n = strlen(s) + 1;
    uint32_t p = emu_alloc(e, (uint32_t)n);
    memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

static uint32_t call_onload(emu *e, int mod, const char *label) {
    uint32_t fn = emu_sym_module(e, mod, "JNI_OnLoad");
    if (!fn) { printf("%-9s JNI_OnLoad missing\n", label); return 0; }
    uint32_t args[2] = { arm_jni_vm(e), 0 };
    uint32_t v = emu_call(e, fn, args, 2);
    printf("%-9s JNI_OnLoad -> %#x%s\n", label, v,
           e->main_cpu.stop ? "  [stopped]" : "");
    return v;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGALRM, on_alarm);
    alarm(600);

    const char *main_lib = argc > 1 ? argv[1] : "game/decoded/tekken/lib/armeabi-v7a/libmain.so";
    const char *unity_lib = argc > 2 ? argv[2] : "game/decoded/tekken/lib/armeabi-v7a/libunity.so";

    emu e;
    if (emu_init(&e, getenv("ARMHOST_TRACE") != 0) != 0) return 1;

    char libdir[400];
    snprintf(libdir, sizeof libdir, "%s", unity_lib);
    char *slash = strrchr(libdir, '/');
    if (slash) *slash = 0;
    emu_set_libdir(&e, libdir);
    printf("guest libdir: %s\n", libdir);

    if (!emu_load(&e, main_lib)) return 1;
    int m_main = e.nmods - 1;
    printf("libmain   at %#x\n", e.mods[m_main].base);
    emu_run_ctors(&e, &e.mods[m_main]);
    if (e.main_cpu.stop) { printf("libmain constructors stopped\n"); return 1; }

    uint32_t env = arm_jni_env(&e);
    uint32_t vm = arm_jni_vm(&e);
    printf("JNIEnv %#x  JavaVM %#x\n", env, vm);

    call_onload(&e, m_main, "libmain");

    // Unity's Java side calls this with the full path of the native library.
    uint32_t load = arm_jni_find_native("load");
    if (!load) { printf("NativeLoader.load was not registered\n"); return 1; }
    uint32_t js = guest_string(&e, unity_lib);
    // A JNI native is called as (JNIEnv*, jclass/jobject, args...), so the
    // string is the third argument, not the first.
    uint32_t args[3] = { env, 0, js };
    if (getenv("ARMHOST_STEP"))
        emu_start_step_trace(atoi(getenv("ARMHOST_STEP")));
    uint32_t ok = emu_call(&e, load, args, 3);
    printf("NativeLoader.load(\"%s\") -> %u, modules now %d\n", unity_lib, ok,
           e.nmods);
    if (e.main_cpu.stop) printf("NativeLoader.load stopped the CPU\n");
    if (e.nmods < 2) { printf("dlopen did not load libunity\n"); return 1; }

    int m_unity = e.nmods - 1;
    printf("libunity  at %#x\n", e.mods[m_unity].base);
    // Clear a stop so the next probe runs even if the loader path faulted.
    e.main_cpu.stop = 0;
    call_onload(&e, m_unity, "libunity");

    jni_stats *s = arm_jni_stats();
    printf("JNI: %d FindClass, %d RegisterNatives, %d other calls\n",
           s->find_class_calls, s->register_natives_calls, s->other_calls);
    printf("JNI: last class %s\n", s->last_class);

    emu_fini(&e);
    printf("\nUNITEST_DONE\n");
    return 0;
}
