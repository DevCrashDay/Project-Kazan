/* port64: callback adapters for Set_BattleCoreExtInterface_* with the real delegate signatures
 * (from BattleCoreCL.dll). Guest ABI is AAPCS softfp: args 0-3 in r0-r3 (floats as raw bits),
 * args 4+ on the guest stack. Included by the generated exports_shim.c. */
#include <pthread.h>
#include <stdio.h>
static inline const char *g_str(uint32_t a) { return a ? (const char *)(bcr_arena + a) : ""; }
static inline void *g_ptr(uint32_t a) { return a ? (void *)(bcr_arena + a) : NULL; }
static inline float g_f(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }
static inline uint32_t g_stk(BCRCpu *cpu, int i) { return bcr_ld32(bcr_arena, cpu->r[13] + 4u * (uint32_t)i); }
static uint32_t cb_void_0(BCRCpu *cpu, void *fn) { (void)cpu; ((void (*)(void))fn)(); return 0; }
static uint32_t cb_void_1i(BCRCpu *cpu, void *fn) { ((void (*)(int32_t))fn)((int32_t)cpu->r[0]); return 0; }
static uint32_t cb_u32_1i(BCRCpu *cpu, void *fn) { return ((uint32_t (*)(int32_t))fn)((int32_t)cpu->r[0]); }
static uint32_t cb_str(BCRCpu *cpu, void *fn) { ((void (*)(const char *))fn)(g_str(cpu->r[0])); return 0; }
static uint32_t cb_dbg1(BCRCpu *cpu, void *fn) {
    ((void (*)(float, int32_t, const char *))fn)(g_f(cpu->r[0]), (int32_t)cpu->r[1], g_str(cpu->r[2])); return 0; }
static uint32_t cb_dbg2(BCRCpu *cpu, void *fn) {
    ((void (*)(float, float, int32_t, const char *))fn)(g_f(cpu->r[0]), g_f(cpu->r[1]), (int32_t)cpu->r[2], g_str(cpu->r[3])); return 0; }
static uint32_t cb_p2i(BCRCpu *cpu, void *fn) {
    ((void (*)(void *, void *, int32_t))fn)(g_ptr(cpu->r[0]), g_ptr(cpu->r[1]), (int32_t)cpu->r[2]); return 0; }
static uint32_t cb_pi(BCRCpu *cpu, void *fn) { ((void (*)(void *, int32_t))fn)(g_ptr(cpu->r[0]), (int32_t)cpu->r[1]); return 0; }
static uint32_t cb_pfi(BCRCpu *cpu, void *fn) {
    ((void (*)(void *, float, int32_t))fn)(g_ptr(cpu->r[0]), g_f(cpu->r[1]), (int32_t)cpu->r[2]); return 0; }
static uint32_t cb_req_event(BCRCpu *cpu, void *fn) {
    ((void (*)(const char *, int32_t, void *, uint32_t, uint32_t, uint32_t))fn)(
        g_str(cpu->r[0]), (int32_t)cpu->r[1], g_ptr(cpu->r[2]), cpu->r[3], g_stk(cpu, 0), g_stk(cpu, 1));
    return 0; }
/* LoadResource: C# returns a HOST buffer; the guest needs it inside the arena. Copy it in and
 * remember guest->host so FreeMemory hands C# its own pointer back. */
#define BCR_RES_MAX 1024
static struct { uint32_t g; void *h; } g_res[BCR_RES_MAX];
static pthread_mutex_t g_res_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t cb_load_res(BCRCpu *cpu, void *fn) {
    void *hbuf = NULL; uint32_t hsize = 0;
    int32_t ok = ((int32_t (*)(int32_t, const char *, int32_t, void **, uint32_t *))fn)(
        (int32_t)cpu->r[0], g_str(cpu->r[1]), (int32_t)cpu->r[2], &hbuf, &hsize);
    uint32_t pbuf = cpu->r[3], psize = g_stk(cpu, 0), gbuf = 0;
    if (ok && hbuf) {
        uintptr_t u = (uintptr_t)hbuf, base = (uintptr_t)bcr_arena;
        if (u >= base && u - base < 0x100000000ULL) gbuf = (uint32_t)(u - base);
        else if ((gbuf = bcr_guest_malloc(hsize ? hsize : 1u)) != 0) {
            memcpy(bcr_arena + gbuf, hbuf, hsize);
            int stored = 0;
            pthread_mutex_lock(&g_res_mtx);
            for (int i = 0; i < BCR_RES_MAX; i++) if (!g_res[i].g) { g_res[i].g = gbuf; g_res[i].h = hbuf; stored = 1; break; }
            pthread_mutex_unlock(&g_res_mtx);
            if (!stored) fputs("bcrecomp: LoadResource table full", stderr);
        }
    }
    if (pbuf) bcr_st32(bcr_arena, pbuf, gbuf);
    if (psize) bcr_st32(bcr_arena, psize, hsize);
    return (uint32_t)(ok ? 1 : 0);
}
static uint32_t cb_free_mem(BCRCpu *cpu, void *fn) {
    uint32_t g = cpu->r[0]; void *h = NULL;
    pthread_mutex_lock(&g_res_mtx);
    for (int i = 0; g && i < BCR_RES_MAX; i++) if (g_res[i].g == g) { h = g_res[i].h; g_res[i].g = 0; g_res[i].h = NULL; break; }
    pthread_mutex_unlock(&g_res_mtx);
    if (h) { ((void (*)(void *))fn)(h); bcr_guest_free(g); }
    else ((void (*)(void *))fn)(g_ptr(g));
    return 0;
}
/* GLES_RegisterEventFunc returns a GUEST function (void(int eventId)) that C# hands to GL.IssuePluginEvent,
 * so Unity calls it on the render thread. Return this host trampoline instead and run the guest code. */
static volatile uint32_t g_gles_evt;
static void bcr_gles_event_tramp(int32_t id) {
    uint32_t pc = g_gles_evt, a = (uint32_t)id;
    if (!pc) return;
    bcr_gl_refresh_strings();
    bcr_call_rva_u32(pc, &a, 1);
}
/* Used by BattleCoreCL's Port64Guest.ReadPtr (IL patch, port64/scripts/patch-guest-ptrs.ps1) to turn a
 * 4-byte guest pointer inside an engine event payload into a host address. */
BCR_EXPORT void *bcr_port64_arena_base(void) { if (!bcr_arena) bcr_init(NULL); return bcr_arena; }
