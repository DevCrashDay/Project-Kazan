/* Calls the generated shim's plain C exports the way Mono's DllImport does (dlopen + dlsym). */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf(ok_ ? "PASS " : "FAIL "); if (!ok_) fails++; printf(__VA_ARGS__); printf("\n"); } while (0)

int main(int argc, char **argv) {
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
    int (*inited)(void) = dlsym(h, "BC_Inited");
    float (*scale)(float, float) = dlsym(h, "BC_Scale");
    double (*hyp)(double, double) = dlsym(h, "BC_Hyp");
    int (*create)(int) = dlsym(h, "BC_Create");
    int (*tick)(int, int) = dlsym(h, "BC_Tick");
    int (*snap)(void *, int) = dlsym(h, "BC_Snapshot");
    CHECK(inited() == 1234, "lazy load on first DllImport call + constructors");
    CHECK(scale(3, 4) == 12.5f, "float args/return");
    CHECK(hyp(3, 4) == 5.0, "double args/return");
    CHECK(create(8) == 8, "BC_Create");
    struct { float x, y, vx, vy; int hp; } f[8];
    memset(f, 0, sizeof f);
    CHECK(snap(f, 8) == 160 && f[7].hp == 1000 && f[7].vx > 0.06f, "out-buffer copied back (hp=%d vx=%g)", f[7].hp, f[7].vx);
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < 600; i++) tick(8, 10);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("  600 shim calls of a small tick: %.3f ms per call (call overhead included)\n",
           ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / 600);
    printf(fails ? "\n%d FAILED\n" : "\nGENERATED SHIM C TEST PASSED\n", fails);
    return fails != 0;
}
