// critest - drive the real 32-bit libcri_ware_unity.so inside the armhost emulator.
//
// Phase 4: prove the old host can (1) load the CRI library and run its C++
// constructors, (2) initialise Atom (OpenSL object model + buffer queue),
// (3) load one of the game's ACB/AWB pairs and start a named cue.
//
//   critest [libcri.so [asset-dir]]
//
// With no asset dir it stops after Atom init.

#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include "emu.h"

// Android-only on the glibc test host.
int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[%s] ", tag ? tag : "?");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    (void)prio;
    return 0;
}
int __android_log_write(int prio, const char *tag, const char *text) {
    fprintf(stderr, "[%s] %s\n", tag ? tag : "?", text ? text : "");
    (void)prio;
    return 0;
}
int __system_property_get(const char *name, char *value) { (void)name; if (value) value[0] = 0; return 0; }

static void on_alarm(int sig) { (void)sig; abort(); }

static uint32_t guest_str(emu *e, const char *s) {
    size_t n = strlen(s) + 1;
    uint32_t p = emu_alloc(e, (uint32_t)n);
    if (p) memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

static uint32_t calln(emu *e, const char *name, const uint32_t *a, int n) {
    uint32_t fn = emu_sym(e, name);
    if (!fn) { printf("  %-42s MISSING\n", name); return 0; }
    uint32_t r = emu_call(e, fn, a, n);
    printf("  %-42s -> %u (%#x)%s\n", name, r, r, e->main_cpu.stop ? "  [stopped]" : "");
    return r;
}
static uint32_t call0(emu *e, const char *name) { return calln(e, name, NULL, 0); }
static uint32_t call1(emu *e, const char *name, uint32_t a0) { return calln(e, name, &a0, 1); }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGALRM, on_alarm);
    alarm(180);
    const char *path = argc > 1 ? argv[1] : "game/decoded/tekken/lib/armeabi-v7a/libcri_ware_unity.so";
    emu e;
    if (emu_init(&e, argc > 3) != 0) return 1;
    printf("loading %s\n", path);
    uint32_t base = emu_load(&e, path);
    if (!base) return 1;
    printf("base = %#x, %u thunks\n", base, e.thunks.count);

    if (getenv("CRIHLE_SELFTEST")) {
        // Differential test of the lifted CRI kernels the BGM run does not reach: run each
        // emulated (entry not patched yet), then natively (patched), on identical inputs.
        extern void crihle_install(emu *e, uint32_t base);
        enum { N = 256, NB = 4 * N };
        struct { uint32_t rva; int nargs; const char *what; } k[] = {
            { 0xec198, 3, "dst+=src" }, { 0xec2bc, 4, "dst+=src*g" }, { 0xec424, 5, "ramp" },
            { 0xec694, 3, "copy" }, { 0xc708c, 2, "sin table" },
        };
        int nk = (int)(sizeof k / sizeof k[0]);
        uint32_t dst = emu_alloc(&e, NB), src = emu_alloc(&e, NB);
        static uint8_t want[8][4 * 256];
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 1) crihle_install(&e, base);
            for (int i = 0; i < nk; i++) {
                srand(1234 + i);
                float *d = (float *)(uintptr_t)dst, *s = (float *)(uintptr_t)src;
                for (int j = 0; j < N; j++) { d[j] = (float)rand() / RAND_MAX * 2 - 1; s[j] = (float)rand() / RAND_MAX * 2 - 1; }
                float g0 = 0.731f, g1 = 0.113f; uint32_t g0b, g1b;
                memcpy(&g0b, &g0, 4); memcpy(&g1b, &g1, 4);
                uint32_t a[5] = { dst, src, N, g0b, g1b };
                if (k[i].rva == 0xc708c) { a[0] = N; a[1] = dst; }
                emu_call(&e, base + k[i].rva, a, k[i].nargs);
                if (pass == 0) memcpy(want[i], d, NB);
                else printf("CRIHLE_SELFTEST %#x %-12s %s\n", k[i].rva, k[i].what,
                            memcmp(want[i], d, NB) ? "MISMATCH" : "identical");
            }
        }
    } else
    { extern void crihle_install(emu *e, uint32_t base); crihle_install(&e, base); }
    emu_run_ctors(&e, &e.mods[e.nmods - 1]);
    printf("constructors done%s\n", e.main_cpu.stop ? "  [stopped]" : "");
    if (e.main_cpu.stop) return 1;

    printf("\nversion / init:\n");
    call0(&e, "criWareUnity_GetVersionNumber");
    call0(&e, "criWareUnity_Initialize");
    call0(&e, "criWareUnity_GetFirstError");

    printf("\nAtom config + init:\n");
    {
        // C# CriAtomPlugin.SetConfigParameters defaults come from the Unity CriAtom
        // config asset; zero voices (the library's own default) allocates no voices,
        // so a started cue mixes silence. Names from the IL: max_beatsync_callbacks,
        // standard memory/streaming voices, HCA-MX memory/streaming voices, output rate,
        // ASR channels, in-game preview, server frequency, parameter blocks,
        // categories per playback, buses, VR mode, pointer.
        // CriAtomConfig's own defaults (Assembly-CSharp-firstpass .ctor):
        //   32 virtual voices, 32 limit groups, 32 categories, 2 sequence events/frame,
        //   1 beat-sync callback/frame, 16 memory + 8 streaming standard voices,
        //   0 HCA-MX voices, sampling rate 0 (= device), 2 ASR channels, no preview,
        //   server 60 Hz, 1024 parameter blocks, 4 categories/playback, 8 buses.
        float sf = 60.0f; uint32_t sfb; memcpy(&sfb, &sf, 4);
        uint32_t cp[18] = { 32, 32, 32, 2, 1, 16, 8, 0, 0, 0, 2, 0, sfb, 1024, 4, 8, 0, 0 };
        calln(&e, "criAtomUnity_SetConfigParameters", cp, 18);
    }
    printf("\nAtom init:\n");
    call0(&e, "criAtomUnity_GetAllocatedHeapSize");
    call0(&e, "criAtomUnity_Initialize");
    call0(&e, "criAtomUnity_GetAllocatedHeapSize");

    if (argc > 2 && !e.main_cpu.stop) {
        // CRI derives the AWB path from the ACB's own directory; run from the
        // asset dir so the recorded relative name resolves.
        if (chdir(argv[2]) != 0) perror("chdir");
        const char *acb = getenv("CRI_ACB") ? getenv("CRI_ACB") : "rm_Bgm_menu.acb";
        const char *awb = getenv("CRI_AWB") ? getenv("CRI_AWB") : "rm_Bgm_menu.awb";
        uint32_t ra[4] = { 0, guest_str(&e, "TF_sound_v1.acf"), 0, 0 };
        printf("\nACF register:\n");
        calln(&e, "criAtomEx_RegisterAcfFile", ra, 4);
        printf("\nACB load: %s (cwd=%s)\n", acb, argv[2]);
        uint32_t a[6] = { 0, guest_str(&e, acb), 0, guest_str(&e, awb), 0, 0 };
        uint32_t h = calln(&e, "criAtomExAcb_LoadAcbFile", a, 6);
        if (h) {
            call1(&e, "criAtomExAcb_GetNumCues", h);
            // CueInfo: {id,type,name,user_data,length,num_aisac_controls}
            uint32_t info = emu_alloc(&e, 64);
            uint32_t cue_name = 0;
            if (info) {
                memset((void *)(uintptr_t)info, 0, 64);
                uint32_t ci[3] = { h, 0, info };
                calln(&e, "criAtomExAcb_GetCueInfoByIndex", ci, 3);
                uint32_t namep = 0;
                memcpy(&namep, (void *)(uintptr_t)(info + 8), 4);
                printf("  cue[0] name ptr = %#x", namep);
                if (namep) printf(" \"%s\"", (const char *)(uintptr_t)namep);
                printf("\n");
                cue_name = namep;
            }
            uint32_t cfg = emu_alloc(&e, 256);
            if (cfg) {
                // The Unity wrapper's CriAtomExPlayer.Config is only 20 bytes:
                //   int32 voiceAllocationMethod, int32 maxPathStrings, int32 maxPath,
                //   int32 updatesTime, int32 enableAudioSyncedTimer
                // (see CriAtomExPlayer::.ctor in Assembly-CSharp-firstpass). Its
                // defaults are updatesTime=1; a zeroed struct leaves the player's
                // clock stopped and the mix silent.
                memset((void *)(uintptr_t)cfg, 0, 256);
                const uint32_t one = 1;
                memcpy((void *)(uintptr_t)(cfg + 12), &one, 4);   // updatesTime
            }
            uint32_t pc[3] = { cfg, 0, 0 };
            uint32_t player = calln(&e, "criAtomExPlayer_Create", pc, 3);
            if (player) {
                uint32_t s[3] = { player, h, cue_name ? cue_name : guest_str(&e, "rm_Bgm_menu") };
                calln(&e, "criAtomExPlayer_SetCueName", s, 3);
                uint32_t pb = call1(&e, "criAtomExPlayer_Start", player);
                int play = getenv("CRI_PLAY_MS") ? atoi(getenv("CRI_PLAY_MS")) / 20 : 150;   // default 3 s
                for (int i = 0; i < play && !e.main_cpu.stop; i++) usleep(20000);
                call1(&e, "criAtomExPlayer_GetStatus", player);
                if (pb) { uint32_t pa = pb; calln(&e, "criAtomExPlayback_GetStatus", &pa, 1); }
            }
        }
    }

    { extern void crihle_stats(void); crihle_stats(); }   // per-entry native call counts
    emu_dump_threads(&e);
    // A live Atom/OpenSL engine keeps its threads; emu_fini would wait for them.
    // The process exit is the teardown here.
    printf("CRITEST_DONE\n");
    _exit(0);
    emu_fini(&e);
    return 0;
}