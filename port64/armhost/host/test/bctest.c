// bctest - drive the real 32-bit libBattleCore.so through the C runtime.
//
// Mirrors port64/re/arm32lab/test_battlecore.py, which validated the same sequence
// in Python: load, constructors, Create, IsExist, 120 Tick frames.

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "emu.h"

// A watchdog, so a deadlocked guest shows up as a crash under gdb instead of
// hanging a test run forever.
static void on_alarm(int sig) {
    (void)sig;
    abort();
}

static uint32_t f32bits(float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static uint32_t call1(emu *e, const char *name, uint32_t a0) {
    uint32_t fn = emu_sym(e, name);
    if (!fn) { printf("  %-40s MISSING\n", name); return 0; }
    uint32_t r = emu_call(e, fn, &a0, 1);
    printf("  %-40s -> %u (%#x)%s\n", name, r, r, e->main_cpu.stop ? "  [stopped]" : "");
    return r;
}

static uint32_t call0(emu *e, const char *name) {
    uint32_t fn = emu_sym(e, name);
    if (!fn) { printf("  %-40s MISSING\n", name); return 0; }
    uint32_t r = emu_call(e, fn, 0, 0);
    printf("  %-40s -> %u (%#x)%s\n", name, r, r, e->main_cpu.stop ? "  [stopped]" : "");
    return r;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGALRM, on_alarm);
    alarm(60);
    const char *path = argc > 1 ? argv[1]
                                : "game/decoded/tekken/lib/armeabi-v7a/libBattleCore.so";
    emu e;
    if (emu_init(&e, argc > 2) != 0) return 1;

    printf("loading %s\n", path);
    uint32_t base = emu_load(&e, path);
    if (!base) return 1;
    printf("base = %#x\n", base);

    double t0 = now_ms();
    emu_module *m = &e.mods[e.nmods - 1];
    emu_run_ctors(&e, m);
    printf("constructors: %.1f ms%s\n", now_ms() - t0, e.main_cpu.stop ? "  [stopped]" : "");
    if (e.main_cpu.stop) return 1;

    printf("\nengine lifecycle:\n");
    uint32_t obj = call0(&e, "BattleCoreEngineCreate");
    if (!obj) return 1;
    call0(&e, "BattleCoreEngineIsExist");
    call0(&e, "BattleCoreEngineGetMyPlayerNo");

    uint32_t tick = emu_sym(&e, "BattleCoreEngineTick");
    if (!tick) { printf("Tick missing\n"); return 1; }

    const char *fs = getenv("BC_FRAMES");
    const int frames = fs ? atoi(fs) : 120;
    uint32_t args[2] = { f32bits(1.0f / 60.0f), 1 };
    int ok = 0;
    double t1 = now_ms();
    for (int i = 0; i < frames; i++) {
        uint32_t r = emu_call(&e, tick, args, 2);
        if (r == 1) ok++;
        if (e.main_cpu.stop) { printf("tick %d stopped\n", i); break; }
    }
    double dt = now_ms() - t1;
    printf("  %-40s %d/%d frames returned 1, %.2f ms/frame (%.0f fps)\n",
           "BattleCoreEngineTick", ok, frames, dt / frames, 1000.0 / (dt / frames));

    emu_dump_threads(&e);

    call0(&e, "BattleCoreEngineGetTickTime");
    call0(&e, "BattleCoreEngineGetUsedMemorySize");
    call0(&e, "BattleCoreEngineIsExist");

    // Shutdown: the engine tells its workers to quit and joins them.
    call0(&e, "BattleCoreEngineDelete");
    call0(&e, "BattleCoreEngineIsExist");

    emu_fini(&e);
    printf("\nBCTEST_DONE\n");
    return 0;
}
