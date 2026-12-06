/* Host-side test: loads libsample.so (ARM32) into arm32emu and checks each feature. */
#include "../arm32emu.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c, ...) do { if (c) printf("PASS "); else { printf("FAIL "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static uint64_t jni(arm32emu *e, int is_vm, int idx, void *u) {
    (void)u; char s[128], sig[64];
    if (is_vm) return 0;
    switch (idx) {
    case 6: arm32emu_read_str(e, arm32emu_arg(e, 1), s, sizeof s); printf("  jni FindClass(%s)\n", s); return 0x100;
    case 113: arm32emu_read_str(e, arm32emu_arg(e, 2), s, sizeof s); arm32emu_read_str(e, arm32emu_arg(e, 3), sig, sizeof sig);
              printf("  jni GetStaticMethodID(%s %s)\n", s, sig); return 0x200;
    case 129: printf("  jni CallStaticIntMethod(cls=0x%x mid=0x%x arg=%d)\n", arm32emu_arg(e, 1), arm32emu_arg(e, 2), arm32emu_arg(e, 3));
              return arm32emu_arg(e, 3) * 2;
    }
    printf("  jni slot %d not handled\n", idx); return 0;
}
static char lastlog[512];
static void logf_(int p, const char *t, const char *m, void *u) { (void)u; snprintf(lastlog, sizeof lastlog, "%d %s %s", p, t, m); printf("  log: %s\n", lastlog); }

static double now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }

int main(int argc, char **argv) {
    char err[256];
    arm32emu *e = arm32emu_new(err, sizeof err);
    if (!e) { printf("new failed: %s\n", err); return 1; }
    arm32emu_set_jni(e, jni, NULL);
    arm32emu_set_log(e, logf_, NULL);
    int r = arm32emu_add_lib_file(e, argc > 1 ? argv[1] : "libsample.so");
    CHECK(r == 0, "load (%s)", arm32emu_error(e));
    const char *const *m = arm32emu_missing_imports(e);
    printf("  missing imports:"); for (; *m; m++) printf(" %s", *m); printf("\n");
    CHECK(arm32emu_init(e) == 0, "init/constructors (%s)", arm32emu_error(e));
    CHECK((uint32_t)arm32emu_call(e, arm32emu_sym(e, "BC_Inited"), NULL, 0) == 1234, "static constructor ran");

    float a = 3.0f, b = 4.0f; uint32_t args[4]; memcpy(&args[0], &a, 4); memcpy(&args[1], &b, 4);
    uint32_t fr = (uint32_t)arm32emu_call(e, arm32emu_sym(e, "BC_Scale"), args, 2); float f; memcpy(&f, &fr, 4);
    CHECK(f == 12.5f, "softfp float call: %g (%s)", f, arm32emu_error(e));
    double da = 3, db = 4; memcpy(&args[0], &da, 8); memcpy(&args[2], &db, 8);
    uint64_t dr = arm32emu_call(e, arm32emu_sym(e, "BC_Hyp"), args, 4); double d; memcpy(&d, &dr, 8);
    CHECK(d == 5.0, "double args + VFP sqrt: %g (%s)", d, arm32emu_error(e));

    args[0] = 64;
    CHECK((uint32_t)arm32emu_call(e, arm32emu_sym(e, "BC_Create"), args, 1) == 64, "malloc/memset/snprintf/log (%s)", arm32emu_error(e));
    CHECK(strstr(lastlog, "created 64 fighters, first hp=1000 f=1.50 (ok)") != NULL, "formatted log text");

    uint32_t vm = arm32emu_guest_vm(e); uint32_t a2[2] = { vm, 0 };
    CHECK((uint32_t)arm32emu_call(e, arm32emu_sym(e, "JNI_OnLoad"), a2, 2) == 0x10006, "JNI_OnLoad + GetEnv");
    args[0] = 21;
    CHECK((uint32_t)arm32emu_call(e, arm32emu_sym(e, "BC_SendToJava"), args, 1) == 42, "JNI FindClass/GetStaticMethodID/CallStaticIntMethod (%s)", arm32emu_error(e));

    uint32_t buf = arm32emu_malloc(e, 64 * 20); args[0] = buf; args[1] = 64;
    CHECK((uint32_t)arm32emu_call(e, arm32emu_sym(e, "BC_Snapshot"), args, 2) == 64 * 20, "memcpy into host-allocated guest buffer");
    int hp; arm32emu_read(e, buf + 16, &hp, 4);
    CHECK(hp == 1000, "copy-out of guest state (hp=%d)", hp);

    args[0] = 5;
    CHECK((int)(signed char)arm32emu_call(e, arm32emu_sym(e, "BC_Guarded"), args, 1) == 10, "stack protector path (%s)", arm32emu_error(e));
    arm32emu_call(e, arm32emu_sym(e, "BC_Missing"), NULL, 0);
    CHECK(strstr(arm32emu_error(e), "some_unknown_func") != NULL, "missing import reported: %s", arm32emu_error(e));

    /* timing: 64 fighters x 100 inner iterations = 6400 updates with sinf per frame */
    args[0] = 64; args[1] = 100;
    uint32_t first = (uint32_t)arm32emu_call(e, arm32emu_sym(e, "BC_Tick"), args, 2);
    double t0 = now(); int frames = 600; uint64_t tc0 = arm32emu_thunk_calls(e);
    for (int i = 0; i < frames; i++) arm32emu_call(e, arm32emu_sym(e, "BC_Tick"), args, 2);
    double dt = now() - t0;
    CHECK(first != 0 && !arm32emu_error(e)[0], "tick ran (%s)", arm32emu_error(e));
    printf("  timing: %.3f ms per frame (6400 fighter updates + %llu sinf thunks/frame), budget at 60 fps is 16.7 ms\n",
           dt * 1000 / frames, (unsigned long long)((arm32emu_thunk_calls(e) - tc0) / frames));
    arm32emu_free(e);
    printf(fails ? "\n%d FAILED\n" : "\nALL PASSED\n", fails);
    return fails != 0;
}
