#define _GNU_SOURCE
#include "bcrecomp_rt.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <zlib.h>

#ifdef __ANDROID__
#include <android/log.h>
#define BCR_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "bcrecomp", __VA_ARGS__)
#define BCR_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "bcrecomp", __VA_ARGS__)
#else
#define BCR_LOGI(...) do { if (bcr_verbose) { fprintf(stderr, "[bcrecomp] " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define BCR_LOGE(...) do { fprintf(stderr, "[bcrecomp ERROR] " __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#endif

/* Exact 512-byte ARMv7 Cortex-A15 NEON vrsqrte.f32 LUT (verified 0-mismatch vs Unicorn) */
const uint8_t bcr_rsqrte_lut[512] = {
    0x69, 0x69, 0x68, 0x68, 0x67, 0x67, 0x65, 0x65, 0x64, 0x64, 0x63, 0x63, 0x61, 0x61, 0x60, 0x60,
    0x5f, 0x5f, 0x5d, 0x5d, 0x5c, 0x5c, 0x5b, 0x5b, 0x5a, 0x5a, 0x58, 0x58, 0x57, 0x57, 0x56, 0x56,
    0x55, 0x55, 0x54, 0x54, 0x52, 0x52, 0x51, 0x51, 0x50, 0x50, 0x4f, 0x4f, 0x4e, 0x4e, 0x4d, 0x4d,
    0x4c, 0x4c, 0x4b, 0x4b, 0x4a, 0x4a, 0x48, 0x48, 0x47, 0x47, 0x46, 0x46, 0x45, 0x45, 0x44, 0x44,
    0x43, 0x43, 0x42, 0x42, 0x41, 0x41, 0x40, 0x40, 0x3f, 0x3f, 0x3e, 0x3e, 0x3d, 0x3d, 0x3c, 0x3c,
    0x3c, 0x3c, 0x3b, 0x3b, 0x3a, 0x3a, 0x39, 0x39, 0x38, 0x38, 0x37, 0x37, 0x36, 0x36, 0x35, 0x35,
    0x34, 0x34, 0x33, 0x33, 0x33, 0x33, 0x32, 0x32, 0x31, 0x31, 0x30, 0x30, 0x2f, 0x2f, 0x2e, 0x2e,
    0x2e, 0x2e, 0x2d, 0x2d, 0x2c, 0x2c, 0x2b, 0x2b, 0x2a, 0x2a, 0x2a, 0x2a, 0x29, 0x29, 0x28, 0x28,
    0x27, 0x27, 0x26, 0x26, 0x26, 0x26, 0x25, 0x25, 0x24, 0x24, 0x23, 0x23, 0x23, 0x23, 0x22, 0x22,
    0x21, 0x21, 0x21, 0x21, 0x20, 0x20, 0x1f, 0x1f, 0x1e, 0x1e, 0x1e, 0x1e, 0x1d, 0x1d, 0x1c, 0x1c,
    0x1c, 0x1c, 0x1b, 0x1b, 0x1a, 0x1a, 0x1a, 0x1a, 0x19, 0x19, 0x18, 0x18, 0x18, 0x18, 0x17, 0x17,
    0x16, 0x16, 0x16, 0x16, 0x15, 0x15, 0x14, 0x14, 0x14, 0x14, 0x13, 0x13, 0x13, 0x13, 0x12, 0x12,
    0x11, 0x11, 0x11, 0x11, 0x10, 0x10, 0x10, 0x10, 0x0f, 0x0f, 0x0e, 0x0e, 0x0e, 0x0e, 0x0d, 0x0d,
    0x0d, 0x0d, 0x0c, 0x0c, 0x0b, 0x0b, 0x0b, 0x0b, 0x0a, 0x0a, 0x0a, 0x0a, 0x09, 0x09, 0x09, 0x09,
    0x08, 0x08, 0x08, 0x08, 0x07, 0x07, 0x06, 0x06, 0x06, 0x06, 0x05, 0x05, 0x05, 0x05, 0x04, 0x04,
    0x04, 0x04, 0x03, 0x03, 0x03, 0x03, 0x02, 0x02, 0x02, 0x02, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00,
    0xff, 0xff, 0xfd, 0xfd, 0xfb, 0xfb, 0xf9, 0xf9, 0xf7, 0xf7, 0xf5, 0xf5, 0xf3, 0xf3, 0xf2, 0xf2,
    0xf0, 0xf0, 0xee, 0xee, 0xec, 0xec, 0xea, 0xea, 0xe9, 0xe9, 0xe7, 0xe7, 0xe5, 0xe5, 0xe4, 0xe4,
    0xe2, 0xe2, 0xe0, 0xe0, 0xdf, 0xdf, 0xdd, 0xdd, 0xdb, 0xdb, 0xda, 0xda, 0xd8, 0xd8, 0xd7, 0xd7,
    0xd5, 0xd5, 0xd4, 0xd4, 0xd2, 0xd2, 0xd1, 0xd1, 0xcf, 0xcf, 0xce, 0xce, 0xcc, 0xcc, 0xcb, 0xcb,
    0xc9, 0xc9, 0xc8, 0xc8, 0xc6, 0xc6, 0xc5, 0xc5, 0xc4, 0xc4, 0xc2, 0xc2, 0xc1, 0xc1, 0xc0, 0xc0,
    0xbe, 0xbe, 0xbd, 0xbd, 0xbc, 0xbc, 0xba, 0xba, 0xb9, 0xb9, 0xb8, 0xb8, 0xb7, 0xb7, 0xb5, 0xb5,
    0xb4, 0xb4, 0xb3, 0xb3, 0xb2, 0xb2, 0xb0, 0xb0, 0xaf, 0xaf, 0xae, 0xae, 0xad, 0xad, 0xac, 0xac,
    0xaa, 0xaa, 0xa9, 0xa9, 0xa8, 0xa8, 0xa7, 0xa7, 0xa6, 0xa6, 0xa5, 0xa5, 0xa4, 0xa4, 0xa3, 0xa3,
    0xa2, 0xa2, 0xa0, 0xa0, 0x9f, 0x9f, 0x9e, 0x9e, 0x9d, 0x9d, 0x9c, 0x9c, 0x9b, 0x9b, 0x9a, 0x9a,
    0x99, 0x99, 0x98, 0x98, 0x97, 0x97, 0x96, 0x96, 0x95, 0x95, 0x94, 0x94, 0x93, 0x93, 0x92, 0x92,
    0x91, 0x91, 0x90, 0x90, 0x8f, 0x8f, 0x8e, 0x8e, 0x8d, 0x8d, 0x8c, 0x8c, 0x8c, 0x8c, 0x8b, 0x8b,
    0x8a, 0x8a, 0x89, 0x89, 0x88, 0x88, 0x87, 0x87, 0x86, 0x86, 0x85, 0x85, 0x84, 0x84, 0x83, 0x83,
    0x83, 0x83, 0x82, 0x82, 0x81, 0x81, 0x80, 0x80, 0x7f, 0x7f, 0x7e, 0x7e, 0x7e, 0x7e, 0x7d, 0x7d,
    0x7c, 0x7c, 0x7b, 0x7b, 0x7a, 0x7a, 0x79, 0x79, 0x79, 0x79, 0x78, 0x78, 0x77, 0x77, 0x76, 0x76,
    0x76, 0x76, 0x75, 0x75, 0x74, 0x74, 0x73, 0x73, 0x72, 0x72, 0x72, 0x72, 0x71, 0x71, 0x70, 0x70,
    0x6f, 0x6f, 0x6f, 0x6f, 0x6e, 0x6e, 0x6d, 0x6d, 0x6d, 0x6d, 0x6c, 0x6c, 0x6b, 0x6b, 0x6a, 0x6a,
};

/* Embedded original ELF32 image provided by generated elf_image.c */
extern const uint8_t bcr_embedded_elf[];
extern const size_t  bcr_embedded_elf_size;

uint8_t *bcr_arena = NULL;
static int bcr_initialized = 0;
static int bcr_ctors_ran = 0;
static int bcr_verbose = 0;
static int bcr_compat_heap = 0;
static pthread_mutex_t bcr_init_mtx = PTHREAD_MUTEX_INITIALIZER;

static __thread BCRCpu *tls_cpu = NULL;
static BCRCpu g_main_cpu;

static uint32_t g_exidx_addr = 0;
static uint32_t g_exidx_count = 0;
static uint32_t g_init_array[64];
static int      g_init_count = 0;

typedef struct {
    char     name[128];
    uint32_t addr;
} BCRExport;
static BCRExport *g_exports = NULL;
static int        g_num_exports = 0;

/* Guest data & thunk allocators */
static uint32_t g_next_data = BCR_DATA_BASE;
static uint32_t g_next_thunk = BCR_THUNK_BASE;

typedef void (*BCRThunkHandler)(BCRCpu *cpu);
typedef struct {
    char            name[96];
    uint32_t        addr;
    BCRThunkHandler fn;
} BCRThunkSlot;
static BCRThunkSlot g_thunks[512];
static int          g_num_thunks = 0;

/* Reverse callback slots (guest -> 64-bit host delegate) */
#define BCR_CB_THUNK_OFFSET 0x8000u
typedef uint32_t (*BCRHostCallbackAdapter)(BCRCpu *cpu, void *host_fn);
typedef struct {
    void                  *host_fn;
    BCRHostCallbackAdapter adapter;
} BCRCallbackSlot;
#define BCR_MAX_CALLBACKS 512  /* port64: 0-63 C# delegates, 64+ JNI bridge (port64_jni.c) */
static BCRCallbackSlot g_callbacks[BCR_MAX_CALLBACKS];

/* Guest heap allocator */
static pthread_mutex_t g_heap_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_heap_ptr = BCR_HEAP_BASE;
static uint32_t g_heap_end = BCR_HEAP_BASE + BCR_HEAP_SIZE;

#define BCR_ALLOC_MAGIC 0xBC4EC0DEu
typedef struct {
    uint32_t magic;
    uint32_t size;
    uint32_t next_free;
    uint32_t pad;
} BCRAllocHdr;
static uint32_t g_free_head = 0;

typedef struct {
    uint32_t ptr;
    uint32_t size;
} BCRCompatAlloc;
static BCRCompatAlloc g_compat_allocs[65536];
static int            g_compat_count = 0;

static uint32_t align_up_u32(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

static int map_guest_range(uint32_t addr, uint32_t size) {
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    if (pg == 0) pg = 4096;
    size_t lo = (size_t)addr & ~(pg - 1);
    size_t hi = ((size_t)addr + (size_t)size + pg - 1) & ~(pg - 1);
    if (mprotect(bcr_arena + lo, hi - lo, PROT_READ | PROT_WRITE) != 0) {
        BCR_LOGE("mprotect(0x%zx, 0x%zx) failed: %s", lo, hi - lo, strerror(errno));
        return -1;
    }
    return 0;
}

static uint32_t alloc_data_slot(uint32_t size) {
    uint32_t a = align_up_u32(g_next_data, 16u);
    g_next_data = a + align_up_u32(size ? size : 16u, 16u);
    memset(bcr_arena + a, 0, size);
    return a;
}

uint32_t bcr_guest_malloc_aligned(uint32_t size, uint32_t align) {
    if (size == 0) size = 1;
    if (align < 16u) align = 16u;
    pthread_mutex_lock(&g_heap_mtx);
    if (bcr_compat_heap) {
        uint32_t addr = align_up_u32(g_heap_ptr, align);
        uint32_t next = addr + align_up_u32(size, 16u);
        if (next > g_heap_end) {
            pthread_mutex_unlock(&g_heap_mtx);
            BCR_LOGE("guest compat heap exhausted");
            return 0;
        }
        g_heap_ptr = next;
        if (g_compat_count < 65536) {
            g_compat_allocs[g_compat_count].ptr = addr;
            g_compat_allocs[g_compat_count].size = size;
            g_compat_count++;
        }
        pthread_mutex_unlock(&g_heap_mtx);
        return addr;
    }

    if (align == 16u) {
        uint32_t prev = 0, cur = g_free_head;
        uint32_t need = align_up_u32(size, 16u);
        while (cur != 0) {
            BCRAllocHdr hdr;
            memcpy(&hdr, bcr_arena + cur - 16u, 16);
            if (hdr.size >= need && hdr.size <= need + 64u) {
                if (prev == 0) g_free_head = hdr.next_free;
                else {
                    BCRAllocHdr ph;
                    memcpy(&ph, bcr_arena + prev - 16u, 16);
                    ph.next_free = hdr.next_free;
                    memcpy(bcr_arena + prev - 16u, &ph, 16);
                }
                hdr.next_free = 0;
                memcpy(bcr_arena + cur - 16u, &hdr, 16);
                pthread_mutex_unlock(&g_heap_mtx);
                return cur;
            }
            prev = cur;
            cur = hdr.next_free;
        }
    }

    uint32_t payload = align_up_u32(g_heap_ptr + 16u, align);
    uint32_t cap = align_up_u32(size, 16u);
    if (payload + cap > g_heap_end) {
        pthread_mutex_unlock(&g_heap_mtx);
        BCR_LOGE("guest heap exhausted (size=%u)", size);
        return 0;
    }
    BCRAllocHdr hdr = { BCR_ALLOC_MAGIC, cap, 0, 0 };
    memcpy(bcr_arena + payload - 16u, &hdr, 16);
    g_heap_ptr = payload + cap;
    pthread_mutex_unlock(&g_heap_mtx);
    return payload;
}

uint32_t bcr_guest_malloc(uint32_t size) {
    return bcr_guest_malloc_aligned(size, 16u);
}

void bcr_guest_free(uint32_t ptr) {
    if (ptr == 0 || bcr_compat_heap) return;
    if (ptr < BCR_HEAP_BASE + 16u || ptr >= g_heap_end) return;
    pthread_mutex_lock(&g_heap_mtx);
    BCRAllocHdr hdr;
    memcpy(&hdr, bcr_arena + ptr - 16u, 16);
    if (hdr.magic == BCR_ALLOC_MAGIC) {
        hdr.next_free = g_free_head;
        memcpy(bcr_arena + ptr - 16u, &hdr, 16);
        g_free_head = ptr;
    }
    pthread_mutex_unlock(&g_heap_mtx);
}

static uint32_t guest_alloc_size(uint32_t ptr) {
    if (ptr == 0) return 0;
    if (bcr_compat_heap) {
        for (int i = g_compat_count - 1; i >= 0; i--) {
            if (g_compat_allocs[i].ptr == ptr) return g_compat_allocs[i].size;
        }
        return 0;
    }
    if (ptr >= BCR_HEAP_BASE + 16u && ptr < g_heap_end) {
        BCRAllocHdr hdr;
        memcpy(&hdr, bcr_arena + ptr - 16u, 16);
        if (hdr.magic == BCR_ALLOC_MAGIC) return hdr.size;
    }
    return 0;
}

/* =========================================================================
 * Pthreads, Mutexes, Condvars, Semaphores, TLS
 * ========================================================================= */
static pthread_mutex_t g_sync_mtx = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    uint32_t        guest_addr;
    pthread_mutex_t mtx;
} BCRGuestMutex;
static BCRGuestMutex *g_mutexes[256];
static int            g_num_mutexes = 0;

static pthread_mutex_t *get_guest_mutex(uint32_t gaddr, int recursive_hint) {
    pthread_mutex_lock(&g_sync_mtx);
    for (int i = 0; i < g_num_mutexes; i++) {
        if (g_mutexes[i]->guest_addr == gaddr) {
            pthread_mutex_t *m = &g_mutexes[i]->mtx;
            pthread_mutex_unlock(&g_sync_mtx);
            return m;
        }
    }
    BCRGuestMutex *gm = (BCRGuestMutex *)calloc(1, sizeof(BCRGuestMutex));
    gm->guest_addr = gaddr;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    /* Check Bionic static initializer ((word0 >> 14) & 3) == 1 for recursive */
    uint32_t w0 = bcr_ld32(bcr_arena, gaddr);
    if (recursive_hint || ((w0 >> 14) & 3u) == 1u) {
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    }
    pthread_mutex_init(&gm->mtx, &attr);
    pthread_mutexattr_destroy(&attr);
    if (g_num_mutexes < 256) g_mutexes[g_num_mutexes++] = gm;
    pthread_mutex_unlock(&g_sync_mtx);
    return &gm->mtx;
}

typedef struct {
    uint32_t       guest_addr;
    pthread_cond_t cond;
} BCRGuestCond;
static BCRGuestCond *g_conds[128];
static int           g_num_conds = 0;

static pthread_cond_t *get_guest_cond(uint32_t gaddr) {
    pthread_mutex_lock(&g_sync_mtx);
    for (int i = 0; i < g_num_conds; i++) {
        if (g_conds[i]->guest_addr == gaddr) {
            pthread_cond_t *c = &g_conds[i]->cond;
            pthread_mutex_unlock(&g_sync_mtx);
            return c;
        }
    }
    BCRGuestCond *gc = (BCRGuestCond *)calloc(1, sizeof(BCRGuestCond));
    gc->guest_addr = gaddr;
    pthread_cond_init(&gc->cond, NULL);
    if (g_num_conds < 128) g_conds[g_num_conds++] = gc;
    pthread_mutex_unlock(&g_sync_mtx);
    return &gc->cond;
}

typedef struct {
    uint32_t guest_addr;
    sem_t    sem;
    int      active;
} BCRGuestSem;
static BCRGuestSem *g_sems[128];
static int          g_num_sems = 0;

static sem_t *get_guest_sem(uint32_t gaddr, int init_now, unsigned int init_val) {
    pthread_mutex_lock(&g_sync_mtx);
    for (int i = 0; i < g_num_sems; i++) {
        if (g_sems[i]->guest_addr == gaddr) {
            if (init_now) {
                if (g_sems[i]->active) sem_destroy(&g_sems[i]->sem);
                sem_init(&g_sems[i]->sem, 0, init_val);
                g_sems[i]->active = 1;
            }
            sem_t *s = &g_sems[i]->sem;
            pthread_mutex_unlock(&g_sync_mtx);
            return s;
        }
    }
    BCRGuestSem *gs = (BCRGuestSem *)calloc(1, sizeof(BCRGuestSem));
    gs->guest_addr = gaddr;
    sem_init(&gs->sem, 0, init_now ? init_val : 0u);
    gs->active = 1;
    if (g_num_sems < 128) g_sems[g_num_sems++] = gs;
    pthread_mutex_unlock(&g_sync_mtx);
    return &gs->sem;
}

typedef struct {
    int       in_use;
    pthread_t host_thr;
    uint32_t  start_pc;
    uint32_t  arg;
    uint32_t  stack_top;
    uint32_t  errno_slot;
    uint32_t  tid;
    uint32_t  ret_val;
} BCRThreadSlot;
static BCRThreadSlot g_threads[BCR_MAX_THREADS];
static uint32_t      g_next_tid = 2;

static void *worker_thread_entry(void *arg) {
    BCRThreadSlot *slot = (BCRThreadSlot *)arg;
    BCRCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[0] = slot->arg;
    cpu.r[13] = slot->stack_top;
    cpu.r[14] = BCR_SENTINEL;
    cpu.errno_guest = slot->errno_slot;
    cpu.tid = slot->tid;
    tls_cpu = &cpu;
    slot->ret_val = bcr_run(&cpu, slot->start_pc, BCR_SENTINEL);
    return NULL;
}

/* Guest pthread_key TLS */
static pthread_key_t g_tls_keys[64];
static int           g_tls_used[64];

/* Guest __cxa_atexit table */
typedef struct { uint32_t fn, arg, dso; } BCRAtExit;
static BCRAtExit g_atexit[256];
static int       g_atexit_cnt = 0;

/* Guest GL strings */
static uint32_t g_gl_vendor = 0, g_gl_renderer = 0, g_gl_version = 0, g_gl_ext = 0;

/* =========================================================================
 * ARM32 EABI printf / scanf format helpers
 * ========================================================================= */
static int guest_vformat(char *out, size_t out_cap, const char *fmt, const uint8_t *va_buf, size_t va_start) {
    size_t pos = va_start;
    size_t w = 0;
    const char *p = fmt;

    #define EMIT_CH(ch) do { if (w + 1 < out_cap) out[w] = (ch); w++; } while (0)
    #define EMIT_STR(s, len) do { \
        for (size_t _i = 0; _i < (len); _i++) EMIT_CH((s)[_i]); \
    } while (0)
    #define NEXT_U32() ({ uint32_t _v = 0; memcpy(&_v, va_buf + pos, 4); pos += 4; _v; })
    #define NEXT_U64() ({ pos = (pos + 7u) & ~7u; uint64_t _v = 0; memcpy(&_v, va_buf + pos, 8); pos += 8; _v; })

    while (*p) {
        if (*p != '%') {
            EMIT_CH(*p++);
            continue;
        }
        const char *spec_start = p++;
        if (*p == '%') {
            EMIT_CH('%');
            p++;
            continue;
        }
        char subfmt[64];
        size_t sf = 0;
        subfmt[sf++] = '%';
        /* flags */
        while (*p && strchr("-+ #0", *p) && sf < 50) subfmt[sf++] = *p++;
        /* width */
        if (*p == '*') {
            int width = (int)NEXT_U32();
            sf += (size_t)snprintf(subfmt + sf, sizeof(subfmt) - sf, "%d", width);
            p++;
        } else {
            while (*p >= '0' && *p <= '9' && sf < 50) subfmt[sf++] = *p++;
        }
        /* precision */
        if (*p == '.') {
            subfmt[sf++] = *p++;
            if (*p == '*') {
                int prec = (int)NEXT_U32();
                sf += (size_t)snprintf(subfmt + sf, sizeof(subfmt) - sf, "%d", prec);
                p++;
            } else {
                while (*p >= '0' && *p <= '9' && sf < 50) subfmt[sf++] = *p++;
            }
        }
        /* length modifier */
        int is_ll = 0;
        if (*p == 'l') {
            p++;
            if (*p == 'l') { is_ll = 1; p++; }
        } else if (*p == 'h') {
            p++;
            if (*p == 'h') p++;
        } else if (*p == 'z' || *p == 't') {
            p++;
        } else if (*p == 'j') {
            is_ll = 1; p++;
        }

        char conv = *p ? *p++ : '\0';
        char tmp[512];
        int n = 0;
        if (conv == 's') {
            uint32_t gstr = NEXT_U32();
            const char *s = gstr ? (const char *)(bcr_arena + gstr) : "(null)";
            subfmt[sf++] = 's'; subfmt[sf] = '\0';
            n = snprintf(tmp, sizeof(tmp), subfmt, s);
        } else if (conv == 'c') {
            int c = (int)NEXT_U32();
            subfmt[sf++] = 'c'; subfmt[sf] = '\0';
            n = snprintf(tmp, sizeof(tmp), subfmt, c);
        } else if (conv == 'd' || conv == 'i') {
            if (is_ll) {
                long long v = (long long)NEXT_U64();
                subfmt[sf++] = 'l'; subfmt[sf++] = 'l'; subfmt[sf++] = conv; subfmt[sf] = '\0';
                n = snprintf(tmp, sizeof(tmp), subfmt, v);
            } else {
                int v = (int)NEXT_U32();
                subfmt[sf++] = conv; subfmt[sf] = '\0';
                n = snprintf(tmp, sizeof(tmp), subfmt, v);
            }
        } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
            if (is_ll) {
                unsigned long long v = (unsigned long long)NEXT_U64();
                subfmt[sf++] = 'l'; subfmt[sf++] = 'l'; subfmt[sf++] = conv; subfmt[sf] = '\0';
                n = snprintf(tmp, sizeof(tmp), subfmt, v);
            } else {
                unsigned int v = (unsigned int)NEXT_U32();
                subfmt[sf++] = conv; subfmt[sf] = '\0';
                n = snprintf(tmp, sizeof(tmp), subfmt, v);
            }
        } else if (conv == 'p') {
            unsigned int v = (unsigned int)NEXT_U32();
            n = snprintf(tmp, sizeof(tmp), "0x%x", v);
        } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {
            uint64_t bits = NEXT_U64();
            double d;
            memcpy(&d, &bits, 8);
            subfmt[sf++] = conv; subfmt[sf] = '\0';
            n = snprintf(tmp, sizeof(tmp), subfmt, d);
        } else {
            (void)spec_start;
            continue;
        }
        if (n > 0) EMIT_STR(tmp, (size_t)n);
    }
    if (out_cap > 0) {
        out[w < out_cap ? w : out_cap - 1] = '\0';
    }
    #undef EMIT_CH
    #undef EMIT_STR
    #undef NEXT_U32
    #undef NEXT_U64
    return (int)w;
}

/* =========================================================================
 * Host Import Thunks
 * ========================================================================= */
static void th_nop(BCRCpu *cpu) { cpu->r[0] = 0; }
static void th_errno(BCRCpu *cpu) { cpu->r[0] = cpu->errno_guest; }

static void th_malloc(BCRCpu *cpu) { cpu->r[0] = bcr_guest_malloc(cpu->r[0]); }
static void th_calloc(BCRCpu *cpu) {
    uint32_t total = cpu->r[0] * cpu->r[1];
    uint32_t p = bcr_guest_malloc(total);
    if (p && total) memset(bcr_arena + p, 0, total);
    cpu->r[0] = p;
}
static void th_realloc(BCRCpu *cpu) {
    uint32_t old_p = cpu->r[0];
    uint32_t new_sz = cpu->r[1];
    if (old_p == 0) { cpu->r[0] = bcr_guest_malloc(new_sz); return; }
    if (new_sz == 0) { bcr_guest_free(old_p); cpu->r[0] = 0; return; }
    uint32_t old_sz = guest_alloc_size(old_p);
    uint32_t new_p = bcr_guest_malloc(new_sz);
    if (new_p && old_sz) {
        uint32_t copy_n = old_sz < new_sz ? old_sz : new_sz;
        memcpy(bcr_arena + new_p, bcr_arena + old_p, copy_n);
    }
    bcr_guest_free(old_p);
    cpu->r[0] = new_p;
}
static void th_free(BCRCpu *cpu) { bcr_guest_free(cpu->r[0]); cpu->r[0] = 0; }
static void th_memalign(BCRCpu *cpu) {
    cpu->r[0] = bcr_guest_malloc_aligned(cpu->r[1], cpu->r[0]);
}
static void th_posix_memalign(BCRCpu *cpu) {
    uint32_t out_ptr = cpu->r[0], align = cpu->r[1], size = cpu->r[2];
    if (align < 4 || (align & (align - 1u)) != 0) { cpu->r[0] = EINVAL; return; }
    uint32_t p = bcr_guest_malloc_aligned(size, align);
    if (!p) { cpu->r[0] = ENOMEM; return; }
    bcr_st32(bcr_arena, out_ptr, p);
    cpu->r[0] = 0;
}
static void th_mallinfo(BCRCpu *cpu) {
    /* struct mallinfo returned by hidden sret pointer in r0 (40 bytes) */
    memset(bcr_arena + cpu->r[0], 0, 40);
}

static void th_memcpy(BCRCpu *cpu) {
    if (cpu->r[2]) memcpy(bcr_arena + cpu->r[0], bcr_arena + cpu->r[1], cpu->r[2]);
}
static void th_memmove(BCRCpu *cpu) {
    if (cpu->r[2]) memmove(bcr_arena + cpu->r[0], bcr_arena + cpu->r[1], cpu->r[2]);
}
static void th_memset(BCRCpu *cpu) {
    if (cpu->r[2]) memset(bcr_arena + cpu->r[0], (int)(cpu->r[1] & 0xFFu), cpu->r[2]);
}
static void th_aeabi_memset(BCRCpu *cpu) {
    /* ARM RTABI: __aeabi_memset(void *dest [r0], size_t n [r1], int c [r2]) */
    if (cpu->r[1]) memset(bcr_arena + cpu->r[0], (int)(cpu->r[2] & 0xFFu), cpu->r[1]);
}
static void th_memcmp(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)memcmp(bcr_arena + cpu->r[0], bcr_arena + cpu->r[1], cpu->r[2]);
}
static void th_memchr(BCRCpu *cpu) {
    const void *p = memchr(bcr_arena + cpu->r[0], (int)(cpu->r[1] & 0xFFu), cpu->r[2]);
    cpu->r[0] = p ? (uint32_t)((const uint8_t *)p - bcr_arena) : 0u;
}

static void th_strlen(BCRCpu *cpu) {
    cpu->r[0] = cpu->r[0] ? (uint32_t)strlen((const char *)(bcr_arena + cpu->r[0])) : 0u;
}
static void th_strcmp(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)strcmp((const char *)(bcr_arena + cpu->r[0]), (const char *)(bcr_arena + cpu->r[1]));
}
static void th_strcoll(BCRCpu *cpu) { th_strcmp(cpu); }
static void th_strncmp(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)strncmp((const char *)(bcr_arena + cpu->r[0]), (const char *)(bcr_arena + cpu->r[1]), cpu->r[2]);
}
static void th_strncpy(BCRCpu *cpu) {
    char *dst = (char *)(bcr_arena + cpu->r[0]);
    const char *src = (const char *)(bcr_arena + cpu->r[1]);
    size_t n = cpu->r[2];
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = '\0';
}
static void th_strxfrm(BCRCpu *cpu) {
    const char *src = (const char *)(bcr_arena + cpu->r[1]);
    size_t len = strlen(src);
    if (cpu->r[2] > 0 && cpu->r[0]) {
        size_t cp = len < cpu->r[2] - 1 ? len : cpu->r[2] - 1;
        memcpy(bcr_arena + cpu->r[0], src, cp);
        bcr_arena[cpu->r[0] + cp] = 0;
    }
    cpu->r[0] = (uint32_t)len;
}
static void th_strchr(BCRCpu *cpu) {
    const char *p = strchr((const char *)(bcr_arena + cpu->r[0]), (int)cpu->r[1]);
    cpu->r[0] = p ? (uint32_t)((const uint8_t *)p - bcr_arena) : 0u;
}
static void th_strstr(BCRCpu *cpu) {
    const char *p = strstr((const char *)(bcr_arena + cpu->r[0]), (const char *)(bcr_arena + cpu->r[1]));
    cpu->r[0] = p ? (uint32_t)((const uint8_t *)p - bcr_arena) : 0u;
}
static void th_strpbrk(BCRCpu *cpu) {
    const char *p = strpbrk((const char *)(bcr_arena + cpu->r[0]), (const char *)(bcr_arena + cpu->r[1]));
    cpu->r[0] = p ? (uint32_t)((const uint8_t *)p - bcr_arena) : 0u;
}
static void th_strspn(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)strspn((const char *)(bcr_arena + cpu->r[0]), (const char *)(bcr_arena + cpu->r[1]));
}
static void th_strerror(BCRCpu *cpu) {
    static uint32_t err_buf = 0;
    if (!err_buf) err_buf = alloc_data_slot(128);
    snprintf((char *)(bcr_arena + err_buf), 128, "%s", strerror((int)cpu->r[0]));
    cpu->r[0] = err_buf;
}
static void th_strtod(BCRCpu *cpu) {
    const char *s = (const char *)(bcr_arena + cpu->r[0]);
    char *endp = NULL;
    double d = strtod(s, &endp);
    if (cpu->r[1]) {
        bcr_st32(bcr_arena, cpu->r[1], (uint32_t)((const uint8_t *)endp - bcr_arena));
    }
    uint64_t u;
    memcpy(&u, &d, 8);
    cpu->r[0] = (uint32_t)u;
    cpu->r[1] = (uint32_t)(u >> 32);
}
static void th_strtoul(BCRCpu *cpu) {
    const char *s = (const char *)(bcr_arena + cpu->r[0]);
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, (int)cpu->r[2]);
    if (cpu->r[1]) {
        bcr_st32(bcr_arena, cpu->r[1], (uint32_t)((const uint8_t *)endp - bcr_arena));
    }
    cpu->r[0] = (uint32_t)v;
}

static void th_snprintf(BCRCpu *cpu) {
    uint8_t va_buf[272];
    memset(va_buf, 0, 16);
    memcpy(va_buf + 12, &cpu->r[3], 4);
    memcpy(va_buf + 16, bcr_arena + cpu->r[13], 256);
    char *dst = cpu->r[0] ? (char *)(bcr_arena + cpu->r[0]) : NULL;
    size_t cap = cpu->r[0] ? (size_t)cpu->r[1] : 0;
    cpu->r[0] = (uint32_t)guest_vformat(dst, cap, (const char *)(bcr_arena + cpu->r[2]), va_buf, 12);
}
static void th_sprintf(BCRCpu *cpu) {
    uint8_t va_buf[272];
    memset(va_buf, 0, 16);
    memcpy(va_buf + 8, &cpu->r[2], 4);
    memcpy(va_buf + 12, &cpu->r[3], 4);
    memcpy(va_buf + 16, bcr_arena + cpu->r[13], 256);
    cpu->r[0] = (uint32_t)guest_vformat((char *)(bcr_arena + cpu->r[0]), 65536, (const char *)(bcr_arena + cpu->r[1]), va_buf, 8);
}
static void th_vsnprintf(BCRCpu *cpu) {
    char *dst = cpu->r[0] ? (char *)(bcr_arena + cpu->r[0]) : NULL;
    size_t cap = cpu->r[0] ? (size_t)cpu->r[1] : 0;
    cpu->r[0] = (uint32_t)guest_vformat(dst, cap, (const char *)(bcr_arena + cpu->r[2]), bcr_arena, cpu->r[3]);
}
static void th_vsprintf(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)guest_vformat((char *)(bcr_arena + cpu->r[0]), 65536, (const char *)(bcr_arena + cpu->r[1]), bcr_arena, cpu->r[2]);
}
static void th_fprintf(BCRCpu *cpu) {
    uint8_t va_buf[272];
    char tmp[1024];
    memset(va_buf, 0, 16);
    memcpy(va_buf + 8, &cpu->r[2], 4);
    memcpy(va_buf + 12, &cpu->r[3], 4);
    memcpy(va_buf + 16, bcr_arena + cpu->r[13], 256);
    int n = guest_vformat(tmp, sizeof(tmp), (const char *)(bcr_arena + cpu->r[1]), va_buf, 8);
    BCR_LOGI("[guest fprintf] %s", tmp);
    cpu->r[0] = (uint32_t)n;
}
static void th_sscanf(BCRCpu *cpu) {
    const char *src = (const char *)(bcr_arena + cpu->r[0]);
    const char *fmt = (const char *)(bcr_arena + cpu->r[1]);
    uint32_t ptrs[8];
    ptrs[0] = cpu->r[2];
    ptrs[1] = cpu->r[3];
    for (int i = 2; i < 8; i++) ptrs[i] = bcr_ld32(bcr_arena, cpu->r[13] + (uint32_t)((i - 2) * 4));
    void *h[8];
    for (int i = 0; i < 8; i++) h[i] = ptrs[i] ? (void *)(bcr_arena + ptrs[i]) : NULL;
    cpu->r[0] = (uint32_t)sscanf(src, fmt, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
}

/* Wide-char & locale helpers (32-bit wchar_t matches Linux/Android wchar_t!) */
static void th_wcslen(BCRCpu *cpu) {
    const uint32_t *p = (const uint32_t *)(bcr_arena + cpu->r[0]);
    uint32_t n = 0;
    while (p[n]) n++;
    cpu->r[0] = n;
}
static void th_wmemcpy(BCRCpu *cpu) {
    if (cpu->r[2]) memcpy(bcr_arena + cpu->r[0], bcr_arena + cpu->r[1], cpu->r[2] * 4u);
}
static void th_wmemmove(BCRCpu *cpu) {
    if (cpu->r[2]) memmove(bcr_arena + cpu->r[0], bcr_arena + cpu->r[1], cpu->r[2] * 4u);
}
static void th_wmemset(BCRCpu *cpu) {
    uint32_t *d = (uint32_t *)(bcr_arena + cpu->r[0]);
    for (uint32_t i = 0; i < cpu->r[2]; i++) d[i] = cpu->r[1];
}
static void th_wmemcmp(BCRCpu *cpu) {
    const int32_t *a = (const int32_t *)(bcr_arena + cpu->r[0]);
    const int32_t *b = (const int32_t *)(bcr_arena + cpu->r[1]);
    for (uint32_t i = 0; i < cpu->r[2]; i++) {
        if (a[i] != b[i]) { cpu->r[0] = (a[i] < b[i]) ? (uint32_t)-1 : 1u; return; }
    }
    cpu->r[0] = 0;
}
static void th_wmemchr(BCRCpu *cpu) {
    const uint32_t *a = (const uint32_t *)(bcr_arena + cpu->r[0]);
    for (uint32_t i = 0; i < cpu->r[2]; i++) {
        if (a[i] == cpu->r[1]) { cpu->r[0] = cpu->r[0] + i * 4u; return; }
    }
    cpu->r[0] = 0;
}
static void th_btowc(BCRCpu *cpu) {
    int c = (int)cpu->r[0];
    cpu->r[0] = (c == EOF || (unsigned)c > 0x7Fu) ? (uint32_t)WEOF : (uint32_t)c;
}
static void th_wctob(BCRCpu *cpu) {
    uint32_t wc = cpu->r[0];
    cpu->r[0] = (wc <= 0x7Fu) ? wc : (uint32_t)EOF;
}
static void th_mbrtowc(BCRCpu *cpu) {
    uint32_t pwc = cpu->r[0], s = cpu->r[1], n = cpu->r[2];
    if (!s) { cpu->r[0] = 0; return; }
    if (n == 0) { cpu->r[0] = (uint32_t)-2; return; }
    uint8_t ch = bcr_arena[s];
    if (pwc) bcr_st32(bcr_arena, pwc, ch);
    cpu->r[0] = ch ? 1u : 0u;
}
static void th_wcrtomb(BCRCpu *cpu) {
    uint32_t s = cpu->r[0], wc = cpu->r[1];
    if (!s) { cpu->r[0] = 1; return; }
    bcr_arena[s] = (uint8_t)(wc & 0xFFu);
    cpu->r[0] = 1;
}
static void th_towlower(BCRCpu *cpu) { cpu->r[0] = (uint32_t)towlower((wint_t)cpu->r[0]); }
static void th_towupper(BCRCpu *cpu) { cpu->r[0] = (uint32_t)towupper((wint_t)cpu->r[0]); }
static void th_wctype(BCRCpu *cpu) { cpu->r[0] = (uint32_t)wctype((const char *)(bcr_arena + cpu->r[0])); }
static void th_iswctype(BCRCpu *cpu) { cpu->r[0] = (uint32_t)iswctype((wint_t)cpu->r[0], (wctype_t)cpu->r[1]); }
static void th_setlocale(BCRCpu *cpu) {
    static uint32_t c_loc = 0;
    if (!c_loc) { c_loc = alloc_data_slot(8); strcpy((char *)(bcr_arena + c_loc), "C"); }
    cpu->r[0] = c_loc;
}

/* Math helpers (softfp ABI: float in r0, double in r0:r1) */
static float r_as_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t f32_as_r(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static double rr_as_f64(uint32_t lo, uint32_t hi) {
    uint64_t u = ((uint64_t)hi << 32) | lo;
    double d; memcpy(&d, &u, 8); return d;
}
static void set_f64_ret(BCRCpu *cpu, double d) {
    uint64_t u; memcpy(&u, &d, 8);
    cpu->r[0] = (uint32_t)u;
    cpu->r[1] = (uint32_t)(u >> 32);
}

#define DEF_MATH1F(nm, fn) static void th_##nm(BCRCpu *cpu) { cpu->r[0] = f32_as_r(fn(r_as_f32(cpu->r[0]))); }
#define DEF_MATH2F(nm, fn) static void th_##nm(BCRCpu *cpu) { cpu->r[0] = f32_as_r(fn(r_as_f32(cpu->r[0]), r_as_f32(cpu->r[1]))); }
#define DEF_MATH1D(nm, fn) static void th_##nm(BCRCpu *cpu) { set_f64_ret(cpu, fn(rr_as_f64(cpu->r[0], cpu->r[1]))); }
#define DEF_MATH2D(nm, fn) static void th_##nm(BCRCpu *cpu) { set_f64_ret(cpu, fn(rr_as_f64(cpu->r[0], cpu->r[1]), rr_as_f64(cpu->r[2], cpu->r[3]))); }

DEF_MATH1F(sinf, sinf) DEF_MATH1F(cosf, cosf) DEF_MATH1F(tanf, tanf)
DEF_MATH1F(asinf, asinf) DEF_MATH1F(acosf, acosf) DEF_MATH1F(sqrtf, sqrtf)
DEF_MATH1F(floorf, floorf) DEF_MATH1F(ceilf, ceilf) DEF_MATH1F(logf, logf)
DEF_MATH2F(atan2f, atan2f) DEF_MATH2F(powf, powf) DEF_MATH2F(fmodf, fmodf)

DEF_MATH1D(sin, sin) DEF_MATH1D(cos, cos) DEF_MATH1D(tan, tan)
DEF_MATH1D(asin, asin) DEF_MATH1D(acos, acos) DEF_MATH1D(exp, exp)
DEF_MATH1D(log, log) DEF_MATH1D(log10, log10) DEF_MATH1D(sqrt, sqrt)
DEF_MATH1D(floor, floor) DEF_MATH1D(ceil, ceil)
DEF_MATH2D(atan2, atan2) DEF_MATH2D(pow, pow) DEF_MATH2D(fmod, fmod)

static void th_modff(BCRCpu *cpu) {
    float iptr = 0.0f;
    float frac = modff(r_as_f32(cpu->r[0]), &iptr);
    if (cpu->r[1]) bcr_st32(bcr_arena, cpu->r[1], f32_as_r(iptr));
    cpu->r[0] = f32_as_r(frac);
}
static void th_frexp(BCRCpu *cpu) {
    int e = 0;
    double r = frexp(rr_as_f64(cpu->r[0], cpu->r[1]), &e);
    if (cpu->r[2]) bcr_st32(bcr_arena, cpu->r[2], (uint32_t)e);
    set_f64_ret(cpu, r);
}
static void th_isfinitef(BCRCpu *cpu) {
    cpu->r[0] = isfinite(r_as_f32(cpu->r[0])) ? 1u : 0u;
}

/* Zlib */
static void th_crc32(BCRCpu *cpu) {
    const Bytef *buf = cpu->r[1] ? (const Bytef *)(bcr_arena + cpu->r[1]) : Z_NULL;
    cpu->r[0] = (uint32_t)crc32((uLong)cpu->r[0], buf, (uInt)cpu->r[2]);
}
static void th_uncompress(BCRCpu *cpu) {
    uLongf dest_len = (uLongf)bcr_ld32(bcr_arena, cpu->r[1]);
    int rc = uncompress(
        (Bytef *)(bcr_arena + cpu->r[0]), &dest_len,
        (const Bytef *)(bcr_arena + cpu->r[2]), (uLong)cpu->r[3]);
    bcr_st32(bcr_arena, cpu->r[1], (uint32_t)dest_len);
    cpu->r[0] = (uint32_t)rc;
}

/* Thread & sync thunks */
static void th_pthread_create(BCRCpu *cpu) {
    uint32_t thr_out = cpu->r[0];
    uint32_t start_routine = cpu->r[2];
    uint32_t arg = cpu->r[3];
    pthread_mutex_lock(&g_sync_mtx);
    int idx = -1;
    for (int i = 0; i < BCR_MAX_THREADS; i++) {
        if (!g_threads[i].in_use) { idx = i; g_threads[i].in_use = 1; break; }
    }
    uint32_t tid = g_next_tid++;
    pthread_mutex_unlock(&g_sync_mtx);
    if (idx < 0) { cpu->r[0] = EAGAIN; return; }

    BCRThreadSlot *slot = &g_threads[idx];
    slot->start_pc = start_routine;
    slot->arg = arg;
    slot->stack_top = BCR_THREAD_STACK_BASE + (uint32_t)(idx + 1) * BCR_THREAD_STACK_SIZE - 0x100u;
    slot->errno_slot = alloc_data_slot(16);
    slot->tid = tid;
    slot->ret_val = 0;

    int rc = pthread_create(&slot->host_thr, NULL, worker_thread_entry, slot);
    if (rc != 0) {
        slot->in_use = 0;
        cpu->r[0] = (uint32_t)rc;
        return;
    }
    if (thr_out) bcr_st32(bcr_arena, thr_out, (uint32_t)(idx + 1));
    cpu->r[0] = 0;
}
static void th_pthread_join(BCRCpu *cpu) {
    uint32_t handle = cpu->r[0];
    uint32_t ret_out = cpu->r[1];
    if (handle >= 1 && handle <= BCR_MAX_THREADS) {
        BCRThreadSlot *slot = &g_threads[handle - 1];
        if (slot->in_use) {
            pthread_join(slot->host_thr, NULL);
            if (ret_out) bcr_st32(bcr_arena, ret_out, slot->ret_val);
            slot->in_use = 0;
        }
    }
    cpu->r[0] = 0;
}
static void th_pthread_once(BCRCpu *cpu) {
    uint32_t once_addr = cpu->r[0];
    uint32_t init_fn = cpu->r[1];
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n((uint32_t *)(bcr_arena + once_addr), &expected, 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        BCRCpu saved = *cpu;
        cpu->r[14] = BCR_SENTINEL;
        bcr_run(cpu, init_fn, BCR_SENTINEL);
        *cpu = saved;
        __atomic_store_n((uint32_t *)(bcr_arena + once_addr), 2u, __ATOMIC_SEQ_CST);
    } else {
        while (__atomic_load_n((uint32_t *)(bcr_arena + once_addr), __ATOMIC_SEQ_CST) == 1u) {
            sched_yield();
        }
    }
    cpu->r[0] = 0;
}

static void th_mutexattr_init(BCRCpu *cpu) {
    if (cpu->r[0]) bcr_st32(bcr_arena, cpu->r[0], 0);
    cpu->r[0] = 0;
}
static void th_mutexattr_settype(BCRCpu *cpu) {
    if (cpu->r[0]) bcr_st32(bcr_arena, cpu->r[0], cpu->r[1]);
    cpu->r[0] = 0;
}
static void th_mutex_init(BCRCpu *cpu) {
    int rec = 0;
    if (cpu->r[1]) {
        uint32_t t = bcr_ld32(bcr_arena, cpu->r[1]);
        if ((t & 3u) == 1u) rec = 1;
    }
    (void)get_guest_mutex(cpu->r[0], rec);
    cpu->r[0] = 0;
}
static void th_mutex_lock(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)pthread_mutex_lock(get_guest_mutex(cpu->r[0], 0));
}
static void th_mutex_trylock(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)pthread_mutex_trylock(get_guest_mutex(cpu->r[0], 0));
}
static void th_mutex_unlock(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)pthread_mutex_unlock(get_guest_mutex(cpu->r[0], 0));
}

static void th_cond_wait(BCRCpu *cpu) {
    pthread_cond_t *c = get_guest_cond(cpu->r[0]);
    pthread_mutex_t *m = get_guest_mutex(cpu->r[1], 0);
    cpu->r[0] = (uint32_t)pthread_cond_wait(c, m);
}
static void th_cond_signal(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)pthread_cond_signal(get_guest_cond(cpu->r[0]));
}
static void th_cond_broadcast(BCRCpu *cpu) {
    cpu->r[0] = (uint32_t)pthread_cond_broadcast(get_guest_cond(cpu->r[0]));
}

static void th_sem_init(BCRCpu *cpu) {
    (void)get_guest_sem(cpu->r[0], 1, cpu->r[2]);
    cpu->r[0] = 0;
}
static void th_sem_wait(BCRCpu *cpu) {
    sem_t *s = get_guest_sem(cpu->r[0], 0, 0);
    while (sem_wait(s) != 0 && errno == EINTR) {}
    cpu->r[0] = 0;
}
static void th_sem_trywait(BCRCpu *cpu) {
    sem_t *s = get_guest_sem(cpu->r[0], 0, 0);
    if (sem_trywait(s) == 0) cpu->r[0] = 0;
    else { bcr_st32(bcr_arena, cpu->errno_guest, EAGAIN); cpu->r[0] = (uint32_t)-1; }
}
static void th_sem_post(BCRCpu *cpu) {
    sem_post(get_guest_sem(cpu->r[0], 0, 0));
    cpu->r[0] = 0;
}
static void th_sem_getvalue(BCRCpu *cpu) {
    int v = 0;
    sem_getvalue(get_guest_sem(cpu->r[0], 0, 0), &v);
    if (cpu->r[1]) bcr_st32(bcr_arena, cpu->r[1], (uint32_t)v);
    cpu->r[0] = 0;
}
static void th_sem_destroy(BCRCpu *cpu) { cpu->r[0] = 0; }

static void th_key_create(BCRCpu *cpu) {
    pthread_mutex_lock(&g_sync_mtx);
    for (int i = 0; i < 64; i++) {
        if (!g_tls_used[i]) {
            g_tls_used[i] = 1;
            pthread_key_create(&g_tls_keys[i], NULL);
            bcr_st32(bcr_arena, cpu->r[0], (uint32_t)i);
            pthread_mutex_unlock(&g_sync_mtx);
            cpu->r[0] = 0;
            return;
        }
    }
    pthread_mutex_unlock(&g_sync_mtx);
    cpu->r[0] = EAGAIN;
}
static void th_key_delete(BCRCpu *cpu) {
    uint32_t k = cpu->r[0];
    if (k < 64 && g_tls_used[k]) { pthread_key_delete(g_tls_keys[k]); g_tls_used[k] = 0; }
    cpu->r[0] = 0;
}
static void th_setspecific(BCRCpu *cpu) {
    uint32_t k = cpu->r[0];
    if (k < 64 && g_tls_used[k]) pthread_setspecific(g_tls_keys[k], (void *)(uintptr_t)cpu->r[1]);
    cpu->r[0] = 0;
}
static void th_getspecific(BCRCpu *cpu) {
    uint32_t k = cpu->r[0];
    cpu->r[0] = (k < 64 && g_tls_used[k]) ? (uint32_t)(uintptr_t)pthread_getspecific(g_tls_keys[k]) : 0u;
}

/* Unwind, C++ ABI, Time, Misc */
static void th_find_exidx(BCRCpu *cpu) {
    uint32_t pc = cpu->r[0];
    uint32_t pcount = cpu->r[1];
    if (g_exidx_addr && pc >= BCR_LOAD_BASE && pc < BCR_LOAD_BASE + 0x200000u) {
        if (pcount) bcr_st32(bcr_arena, pcount, g_exidx_count);
        cpu->r[0] = g_exidx_addr;
    } else {
        if (pcount) bcr_st32(bcr_arena, pcount, 0);
        cpu->r[0] = 0;
    }
}
static void th_cxa_atexit(BCRCpu *cpu) {
    if (g_atexit_cnt < 256) {
        g_atexit[g_atexit_cnt].fn = cpu->r[0];
        g_atexit[g_atexit_cnt].arg = cpu->r[1];
        g_atexit[g_atexit_cnt].dso = cpu->r[2];
        g_atexit_cnt++;
    }
    cpu->r[0] = 0;
}
static void th_clock(BCRCpu *cpu) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    cpu->r[0] = (uint32_t)(ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000));
}
static void th_clock_gettime(BCRCpu *cpu) {
    struct timespec ts;
    clock_gettime((clockid_t)cpu->r[0], &ts);
    if (cpu->r[1]) {
        bcr_st32(bcr_arena, cpu->r[1], (uint32_t)ts.tv_sec);
        bcr_st32(bcr_arena, cpu->r[1] + 4u, (uint32_t)ts.tv_nsec);
    }
    cpu->r[0] = 0;
}
static void th_time(BCRCpu *cpu) {
    uint32_t t = (uint32_t)time(NULL);
    if (cpu->r[0]) bcr_st32(bcr_arena, cpu->r[0], t);
    cpu->r[0] = t;
}
static void th_usleep(BCRCpu *cpu) { usleep(cpu->r[0]); cpu->r[0] = 0; }
static void th_nanosleep(BCRCpu *cpu) {
    if (cpu->r[0]) {
        struct timespec req;
        req.tv_sec = (time_t)bcr_ld32(bcr_arena, cpu->r[0]);
        req.tv_nsec = (long)bcr_ld32(bcr_arena, cpu->r[0] + 4u);
        nanosleep(&req, NULL);
    }
    cpu->r[0] = 0;
}
static void th_sched_yield(BCRCpu *cpu) { sched_yield(); cpu->r[0] = 0; }
static void th_gettid(BCRCpu *cpu) { cpu->r[0] = cpu->tid ? cpu->tid : 1u; }
static void th_srand48(BCRCpu *cpu) { srand48((long)(int32_t)cpu->r[0]); cpu->r[0] = 0; }
static void th_lrand48(BCRCpu *cpu) { cpu->r[0] = (uint32_t)lrand48(); }

static void th_glGetString(BCRCpu *cpu) {
    switch (cpu->r[0]) {
        case 0x1F00: cpu->r[0] = g_gl_vendor; break;
        case 0x1F01: cpu->r[0] = g_gl_renderer; break;
        case 0x1F02: cpu->r[0] = g_gl_version; break;
        case 0x1F03: cpu->r[0] = g_gl_ext; break;
        default:     cpu->r[0] = g_gl_ext; break;
    }
}

/* port64: report the device's real GL strings to the guest. Called on Unity's render thread (where a GL
 * context is current) by the GLES event trampoline before the guest's event function runs. */
#include <dlfcn.h>
void bcr_gl_refresh_strings(void) {
    static int done;
    if (done) return;
    typedef const unsigned char *(*GetStr)(unsigned);
    GetStr gs = (GetStr)dlsym(RTLD_DEFAULT, "glGetString");
    if (!gs) { void *h = dlopen("libGLESv2.so", RTLD_NOW | RTLD_NOLOAD); if (h) gs = (GetStr)dlsym(h, "glGetString"); }
    if (!gs) return;
    const char *v0 = (const char *)gs(0x1F00);
    if (!v0) return; /* no current context on this thread */
    uint32_t *slots[4] = { &g_gl_vendor, &g_gl_renderer, &g_gl_version, &g_gl_ext };
    for (unsigned i = 0; i < 4; i++) {
        const char *v = (const char *)gs(0x1F00 + i);
        if (!v) continue;
        uint32_t n = (uint32_t)strlen(v) + 1u, g = bcr_guest_malloc(n);
        if (g) { memcpy(bcr_arena + g, v, n); *slots[i] = g; }
    }
    done = 1;
}

/* Stream / File I/O thunks */
typedef struct {
    int   in_use;
    FILE *fp;
} BCRStream;
static BCRStream g_streams[64];

static FILE *guest_stream_fp(uint32_t tok) {
    if (tok >= BCR_STREAM_BASE && tok < BCR_STREAM_BASE + 64 * 16u) {
        int idx = (int)((tok - BCR_STREAM_BASE) >> 4);
        if (g_streams[idx].in_use) return g_streams[idx].fp;
    }
    return NULL;
}
static void th_fopen(BCRCpu *cpu) {
    const char *path = (const char *)(bcr_arena + cpu->r[0]);
    const char *mode = (const char *)(bcr_arena + cpu->r[1]);
    FILE *fp = fopen(path, mode);
    if (!fp) { cpu->r[0] = 0; return; }
    for (int i = 0; i < 64; i++) {
        if (!g_streams[i].in_use) {
            g_streams[i].in_use = 1;
            g_streams[i].fp = fp;
            cpu->r[0] = BCR_STREAM_BASE + (uint32_t)(i * 16);
            return;
        }
    }
    fclose(fp);
    cpu->r[0] = 0;
}
static void th_fclose(BCRCpu *cpu) {
    uint32_t tok = cpu->r[0];
    if (tok >= BCR_STREAM_BASE && tok < BCR_STREAM_BASE + 64 * 16u) {
        int idx = (int)((tok - BCR_STREAM_BASE) >> 4);
        if (g_streams[idx].in_use && g_streams[idx].fp) {
            fclose(g_streams[idx].fp);
            g_streams[idx].fp = NULL;
            g_streams[idx].in_use = 0;
        }
    }
    cpu->r[0] = 0;
}
static void th_fread(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[3]);
    if (!fp) { cpu->r[0] = 0; return; }
    cpu->r[0] = (uint32_t)fread(bcr_arena + cpu->r[0], cpu->r[1], cpu->r[2], fp);
}
static void th_fwrite(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[3]);
    if (!fp) { cpu->r[0] = cpu->r[2]; return; }
    cpu->r[0] = (uint32_t)fwrite(bcr_arena + cpu->r[0], cpu->r[1], cpu->r[2], fp);
}
static void th_fseek(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[0]);
    cpu->r[0] = fp ? (uint32_t)fseek(fp, (long)(int32_t)cpu->r[1], (int)cpu->r[2]) : (uint32_t)-1;
}
static void th_ftell(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[0]);
    cpu->r[0] = fp ? (uint32_t)ftell(fp) : (uint32_t)-1;
}
static void th_getc(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[0]);
    cpu->r[0] = fp ? (uint32_t)fgetc(fp) : (uint32_t)EOF;
}
static void th_ungetc(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[1]);
    cpu->r[0] = fp ? (uint32_t)ungetc((int)cpu->r[0], fp) : (uint32_t)EOF;
}
static void th_fputc(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[1]);
    if (fp) fputc((int)cpu->r[0], fp);
}
static void th_fputs(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[1]);
    if (fp) fputs((const char *)(bcr_arena + cpu->r[0]), fp);
    cpu->r[0] = 0;
}
static void th_fflush(BCRCpu *cpu) {
    FILE *fp = guest_stream_fp(cpu->r[0]);
    if (fp) fflush(fp);
    cpu->r[0] = 0;
}
static void th_write(BCRCpu *cpu) {
    /* Return byte count written */
    cpu->r[0] = cpu->r[2];
}
static void th_writev(BCRCpu *cpu) {
    uint32_t iov = cpu->r[1], iovcnt = cpu->r[2], total = 0;
    for (uint32_t i = 0; i < iovcnt; i++) total += bcr_ld32(bcr_arena, iov + i * 8u + 4u);
    cpu->r[0] = total;
}
static void th_strftime(BCRCpu *cpu) {
    struct tm tm_val;
    memset(&tm_val, 0, sizeof(tm_val));
    uint32_t gtm = cpu->r[3];
    if (gtm) {
        tm_val.tm_sec   = (int)bcr_ld32(bcr_arena, gtm + 0);
        tm_val.tm_min   = (int)bcr_ld32(bcr_arena, gtm + 4);
        tm_val.tm_hour  = (int)bcr_ld32(bcr_arena, gtm + 8);
        tm_val.tm_mday  = (int)bcr_ld32(bcr_arena, gtm + 12);
        tm_val.tm_mon   = (int)bcr_ld32(bcr_arena, gtm + 16);
        tm_val.tm_year  = (int)bcr_ld32(bcr_arena, gtm + 20);
        tm_val.tm_wday  = (int)bcr_ld32(bcr_arena, gtm + 24);
        tm_val.tm_yday  = (int)bcr_ld32(bcr_arena, gtm + 28);
        tm_val.tm_isdst = (int)bcr_ld32(bcr_arena, gtm + 32);
    }
    cpu->r[0] = (uint32_t)strftime(
        (char *)(bcr_arena + cpu->r[0]), cpu->r[1],
        (const char *)(bcr_arena + cpu->r[2]), &tm_val);
}

static void th_abort(BCRCpu *cpu) {
    BCR_LOGE("Guest called abort()! lr=0x%08x", cpu->r[14]);
    abort();
}

static const struct { const char *name; BCRThunkHandler fn; } k_known_thunks[] = {
    {"__errno", th_errno},
    {"malloc", th_malloc}, {"calloc", th_calloc}, {"realloc", th_realloc}, {"free", th_free},
    {"memalign", th_memalign}, {"posix_memalign", th_posix_memalign}, {"mallinfo", th_mallinfo},
    {"memcpy", th_memcpy}, {"__aeabi_memcpy", th_memcpy},
    {"memmove", th_memmove}, {"__aeabi_memmove", th_memmove}, {"__aeabi_memmove4", th_memmove},
    {"memset", th_memset}, {"__aeabi_memset", th_aeabi_memset},
    {"memcmp", th_memcmp}, {"memchr", th_memchr},
    {"strlen", th_strlen}, {"strcmp", th_strcmp}, {"strcoll", th_strcoll},
    {"strncmp", th_strncmp}, {"strncpy", th_strncpy}, {"strxfrm", th_strxfrm},
    {"strchr", th_strchr}, {"strstr", th_strstr}, {"strpbrk", th_strpbrk}, {"strspn", th_strspn},
    {"strerror", th_strerror}, {"strtod", th_strtod}, {"strtoul", th_strtoul},
    {"snprintf", th_snprintf}, {"sprintf", th_sprintf}, {"vsnprintf", th_vsnprintf},
    {"vsprintf", th_vsprintf}, {"fprintf", th_fprintf}, {"sscanf", th_sscanf},
    {"wcslen", th_wcslen}, {"wmemcpy", th_wmemcpy}, {"wmemmove", th_wmemmove},
    {"wmemset", th_wmemset}, {"wmemcmp", th_wmemcmp}, {"wmemchr", th_wmemchr},
    {"btowc", th_btowc}, {"wctob", th_wctob}, {"mbrtowc", th_mbrtowc}, {"wcrtomb", th_wcrtomb},
    {"towlower", th_towlower}, {"towupper", th_towupper}, {"wctype", th_wctype}, {"iswctype", th_iswctype},
    {"setlocale", th_setlocale},
    {"sinf", th_sinf}, {"cosf", th_cosf}, {"tanf", th_tanf}, {"asinf", th_asinf}, {"acosf", th_acosf},
    {"atan2f", th_atan2f}, {"powf", th_powf}, {"sqrtf", th_sqrtf}, {"floorf", th_floorf},
    {"ceilf", th_ceilf}, {"fmodf", th_fmodf}, {"logf", th_logf}, {"modff", th_modff},
    {"sin", th_sin}, {"cos", th_cos}, {"tan", th_tan}, {"asin", th_asin}, {"acos", th_acos},
    {"atan2", th_atan2}, {"exp", th_exp}, {"log", th_log}, {"log10", th_log10},
    {"pow", th_pow}, {"sqrt", th_sqrt}, {"floor", th_floor}, {"ceil", th_ceil},
    {"fmod", th_fmod}, {"frexp", th_frexp}, {"__isfinitef", th_isfinitef},
    {"crc32", th_crc32}, {"uncompress", th_uncompress},
    {"pthread_create", th_pthread_create}, {"pthread_join", th_pthread_join}, {"pthread_once", th_pthread_once},
    {"pthread_attr_init", th_nop}, {"pthread_attr_destroy", th_nop},
    {"pthread_attr_setdetachstate", th_nop}, {"pthread_attr_setstacksize", th_nop},
    {"pthread_setname_np", th_nop},
    {"pthread_mutexattr_init", th_mutexattr_init}, {"pthread_mutexattr_destroy", th_nop},
    {"pthread_mutexattr_settype", th_mutexattr_settype},
    {"pthread_mutex_init", th_mutex_init}, {"pthread_mutex_destroy", th_nop},
    {"pthread_mutex_lock", th_mutex_lock}, {"pthread_mutex_trylock", th_mutex_trylock},
    {"pthread_mutex_unlock", th_mutex_unlock},
    {"pthread_cond_wait", th_cond_wait}, {"pthread_cond_signal", th_cond_signal},
    {"pthread_cond_broadcast", th_cond_broadcast}, {"pthread_cond_destroy", th_nop},
    {"sem_init", th_sem_init}, {"sem_wait", th_sem_wait}, {"sem_trywait", th_sem_trywait},
    {"sem_post", th_sem_post}, {"sem_getvalue", th_sem_getvalue}, {"sem_destroy", th_sem_destroy},
    {"pthread_key_create", th_key_create}, {"pthread_key_delete", th_key_delete},
    {"pthread_setspecific", th_setspecific}, {"pthread_getspecific", th_getspecific},
    {"__gnu_Unwind_Find_exidx", th_find_exidx},
    {"__cxa_atexit", th_cxa_atexit}, {"__cxa_finalize", th_nop},
    {"__google_potentially_blocking_region_begin", th_nop},
    {"__google_potentially_blocking_region_end", th_nop},
    {"clock", th_clock}, {"clock_gettime", th_clock_gettime}, {"time", th_time},
    {"usleep", th_usleep}, {"nanosleep", th_nanosleep}, {"sched_yield", th_sched_yield},
    {"gettid", th_gettid}, {"getpriority", th_nop}, {"setpriority", th_nop},
    {"srand48", th_srand48}, {"lrand48", th_lrand48},
    {"fopen", th_fopen}, {"fclose", th_fclose}, {"fread", th_fread}, {"fwrite", th_fwrite},
    {"fseek", th_fseek}, {"ftell", th_ftell}, {"getc", th_getc}, {"ungetc", th_ungetc},
    {"fputc", th_fputc}, {"putc", th_fputc}, {"fputs", th_fputs}, {"fflush", th_fflush},
    {"write", th_write}, {"writev", th_writev}, {"strftime", th_strftime}, {"setvbuf", th_nop},
    {"glGetString", th_glGetString},
    {"abort", th_abort}, {"__stack_chk_fail", th_abort},
    {NULL, NULL}
};

static uint32_t get_or_make_thunk(const char *name) {
    for (int i = 0; i < g_num_thunks; i++) {
        if (strcmp(g_thunks[i].name, name) == 0) return g_thunks[i].addr;
    }
    int idx = g_num_thunks++;
    uint32_t addr = g_next_thunk;
    g_next_thunk += 4u;
    snprintf(g_thunks[idx].name, sizeof(g_thunks[idx].name), "%s", name);
    g_thunks[idx].addr = addr;
    g_thunks[idx].fn = NULL;
    for (int k = 0; k_known_thunks[k].name != NULL; k++) {
        if (strcmp(k_known_thunks[k].name, name) == 0) {
            g_thunks[idx].fn = k_known_thunks[k].fn;
            break;
        }
    }
    /* Write ARM bx lr (0xe12fff1e) at thunk slot for completeness */
    bcr_st32(bcr_arena, addr, 0xE12FFF1Eu);
    return addr;
}

uint32_t bcr_register_callback(int slot, void *host_fn, BCRHostCallbackAdapter adapter) {
    if (slot < 0 || slot >= BCR_MAX_CALLBACKS || !host_fn) return 0u;
    g_callbacks[slot].host_fn = host_fn;
    g_callbacks[slot].adapter = adapter;
    uint32_t addr = BCR_THUNK_BASE + BCR_CB_THUNK_OFFSET + (uint32_t)(slot * 4);
    bcr_st32(bcr_arena, addr, 0xE12FFF1Eu);
    return addr;
}

static uint32_t exec_thunk(BCRCpu *cpu, uint32_t addr) {
    if (addr >= BCR_THUNK_BASE + BCR_CB_THUNK_OFFSET) {
        int cbslot = (int)((addr - (BCR_THUNK_BASE + BCR_CB_THUNK_OFFSET)) >> 2);
        if (cbslot >= 0 && cbslot < BCR_MAX_CALLBACKS && g_callbacks[cbslot].host_fn && g_callbacks[cbslot].adapter) {
            cpu->r[0] = g_callbacks[cbslot].adapter(cpu, g_callbacks[cbslot].host_fn);
        } else {
            cpu->r[0] = 0;
        }
        return cpu->r[14];
    }

    int idx = (int)((addr - BCR_THUNK_BASE) >> 2);
    if (idx < 0 || idx >= g_num_thunks) {
        BCR_LOGE("Invalid thunk jump to 0x%08x", addr);
        abort();
    }
    const char *nm = g_thunks[idx].name;
    /* Special control-flow thunks: setjmp & longjmp */
    if (strcmp(nm, "setjmp") == 0) {
        uint32_t jb = cpu->r[0];
        for (int i = 0; i < 8; i++) bcr_st32(bcr_arena, jb + (uint32_t)(i * 4), cpu->r[4 + i]);
        bcr_st32(bcr_arena, jb + 32u, cpu->r[13]);
        bcr_st32(bcr_arena, jb + 36u, cpu->r[14]);
        for (int i = 0; i < 8; i++) bcr_st64(bcr_arena, jb + 40u + (uint32_t)(i * 8), cpu->vfp.d[8 + i]);
        cpu->r[0] = 0;
        return cpu->r[14];
    }
    if (strcmp(nm, "longjmp") == 0) {
        uint32_t jb = cpu->r[0];
        uint32_t val = cpu->r[1] ? cpu->r[1] : 1u;
        for (int i = 0; i < 8; i++) cpu->r[4 + i] = bcr_ld32(bcr_arena, jb + (uint32_t)(i * 4));
        cpu->r[13] = bcr_ld32(bcr_arena, jb + 32u);
        cpu->r[14] = bcr_ld32(bcr_arena, jb + 36u);
        for (int i = 0; i < 8; i++) cpu->vfp.d[8 + i] = bcr_ld64(bcr_arena, jb + 40u + (uint32_t)(i * 8));
        cpu->r[0] = val;
        return cpu->r[14];
    }

    if (g_thunks[idx].fn) {
        g_thunks[idx].fn(cpu);
    } else {
        BCR_LOGI("Unhandled import stubbed to 0: %s", nm);
        cpu->r[0] = 0;
    }
    return cpu->r[14];
}

/* =========================================================================
 * Bionic _ctype_ / _tolower_tab_ / _toupper_tab_ initialization
 * ========================================================================= */
static void init_bionic_ctype_tables(uint32_t ctype_addr, uint32_t tolower_addr, uint32_t toupper_addr) {
    if (ctype_addr) {
        bcr_arena[ctype_addr + 0] = 0; /* EOF */
        for (int c = 0; c < 256; c++) {
            uint8_t f = 0;
            if (c >= 'A' && c <= 'Z') f |= 0x01;
            if (c >= 'a' && c <= 'z') f |= 0x02;
            if (c >= '0' && c <= '9') f |= 0x04;
            if (c == ' ' || (c >= 0x09 && c <= 0x0D)) f |= 0x08;
            if ((c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) ||
                (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E)) f |= 0x10;
            if (c < 0x20 || c == 0x7F) f |= 0x20;
            if ((c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) f |= 0x40;
            if (c == ' ') f |= 0x80;
            bcr_arena[ctype_addr + 1 + (uint32_t)c] = f;
        }
    }
    if (tolower_addr) {
        bcr_st16(bcr_arena, tolower_addr, (uint16_t)(int16_t)-1);
        for (int c = 0; c < 256; c++) {
            int lo = (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
            bcr_st16(bcr_arena, tolower_addr + (uint32_t)((c + 1) * 2), (uint16_t)(int16_t)lo);
        }
    }
    if (toupper_addr) {
        bcr_st16(bcr_arena, toupper_addr, (uint16_t)(int16_t)-1);
        for (int c = 0; c < 256; c++) {
            int up = (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c;
            bcr_st16(bcr_arena, toupper_addr + (uint32_t)((c + 1) * 2), (uint16_t)(int16_t)up);
        }
    }
}

/* =========================================================================
 * ELF32 Loader & Relocator
 * ========================================================================= */
int bcr_init_from_bytes(const uint8_t *elf, size_t elf_len) {
    pthread_mutex_lock(&bcr_init_mtx);
    if (bcr_initialized) {
        pthread_mutex_unlock(&bcr_init_mtx);
        return 0;
    }
    if (getenv("BCR_VERBOSE")) bcr_verbose = 1;
    if (getenv("BCR_COMPAT_HEAP")) bcr_compat_heap = 1;

    if (elf_len < 52 || memcmp(elf, "\x7f""ELF\x01\x01", 6) != 0) {
        BCR_LOGE("Invalid ELF32 header");
        pthread_mutex_unlock(&bcr_init_mtx);
        return -1;
    }

    /* Reserve 4 GiB guest address space */
    void *mem = mmap(NULL, 0x100000000ULL, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        BCR_LOGE("4 GiB mmap failed: %s", strerror(errno));
        pthread_mutex_unlock(&bcr_init_mtx);
        return -1;
    }
    bcr_arena = (uint8_t *)mem;

    /* Commit standard guest segments */
    map_guest_range(BCR_STREAM_BASE, BCR_STREAM_SIZE);
    map_guest_range(BCR_THUNK_BASE, BCR_THUNK_SIZE);
    map_guest_range(BCR_DATA_BASE, BCR_DATA_SIZE);
    map_guest_range(BCR_STACK_BASE, BCR_STACK_SIZE);
    map_guest_range(BCR_THREAD_STACK_BASE, BCR_THREAD_STACK_SIZE * BCR_MAX_THREADS);
    map_guest_range(BCR_SENTINEL, 0x1000u);
    map_guest_range(BCR_HEAP_BASE, BCR_HEAP_SIZE);

    uint32_t e_phoff; uint16_t e_phentsize, e_phnum;
    memcpy(&e_phoff, elf + 28, 4);
    memcpy(&e_phentsize, elf + 42, 2);
    memcpy(&e_phnum, elf + 44, 2);

    uint32_t dyn_off = 0;
    for (uint16_t i = 0; i < e_phnum; i++) {
        const uint8_t *ph = elf + e_phoff + i * e_phentsize;
        uint32_t p_type, p_offset, p_vaddr, p_filesz, p_memsz;
        memcpy(&p_type, ph + 0, 4);
        memcpy(&p_offset, ph + 4, 4);
        memcpy(&p_vaddr, ph + 8, 4);
        memcpy(&p_filesz, ph + 16, 4);
        memcpy(&p_memsz, ph + 20, 4);
        if (p_type == 1u) { /* PT_LOAD */
            map_guest_range(BCR_LOAD_BASE + p_vaddr, p_memsz);
            memset(bcr_arena + BCR_LOAD_BASE + p_vaddr, 0, p_memsz);
            if (p_filesz > 0) {
                memcpy(bcr_arena + BCR_LOAD_BASE + p_vaddr, elf + p_offset, p_filesz);
            }
        } else if (p_type == 2u) { /* PT_DYNAMIC */
            dyn_off = p_offset;
        } else if (p_type == 0x70000001u) { /* PT_ARM_EXIDX */
            g_exidx_addr = BCR_LOAD_BASE + p_vaddr;
            g_exidx_count = p_filesz / 8u;
        }
    }

    /* Parse PT_DYNAMIC */
    uint32_t dt_hash = 0, dt_strtab = 0, dt_symtab = 0;
    uint32_t dt_rel = 0, dt_relsz = 0, dt_jmprel = 0, dt_pltrelsz = 0;
    uint32_t dt_init_arr = 0, dt_init_arrsz = 0;
    for (size_t off = dyn_off; off + 8 <= elf_len; off += 8) {
        int32_t tag; uint32_t val;
        memcpy(&tag, elf + off, 4);
        memcpy(&val, elf + off + 4, 4);
        if (tag == 0) break;
        switch (tag) {
            case 4:  dt_hash = val; break;
            case 5:  dt_strtab = val; break;
            case 6:  dt_symtab = val; break;
            case 17: dt_rel = val; break;
            case 18: dt_relsz = val; break;
            case 23: dt_jmprel = val; break;
            case 2:  dt_pltrelsz = val; break;
            case 25: dt_init_arr = val; break;
            case 27: dt_init_arrsz = val; break;
            default: break;
        }
    }

    uint32_t nsyms = 0;
    if (dt_hash) nsyms = bcr_ld32(bcr_arena, BCR_LOAD_BASE + dt_hash + 4u);
    else nsyms = (dt_strtab - dt_symtab) / 16u;

    g_exports = (BCRExport *)calloc(nsyms, sizeof(BCRExport));
    g_num_exports = 0;

    /* Pre-allocate data imports */
    uint32_t data_sF = 0, data_guard = 0, data_ctype = 0, data_tolower = 0, data_toupper = 0;
    uint32_t ptr_ctype = 0, ptr_tolower = 0, ptr_toupper = 0;

    for (uint32_t i = 1; i < nsyms; i++) {
        uint32_t sym_a = BCR_LOAD_BASE + dt_symtab + i * 16u;
        uint32_t st_name = bcr_ld32(bcr_arena, sym_a + 0);
        uint32_t st_val  = bcr_ld32(bcr_arena, sym_a + 4);
        uint16_t st_shndx = bcr_ld16(bcr_arena, sym_a + 14);
        const char *nm = st_name ? (const char *)(bcr_arena + BCR_LOAD_BASE + dt_strtab + st_name) : "";
        if (st_shndx != 0 && nm[0]) {
            snprintf(g_exports[g_num_exports].name, sizeof(g_exports[0].name), "%s", nm);
            g_exports[g_num_exports].addr = BCR_LOAD_BASE + st_val;
            g_num_exports++;
        }
    }

    /* Apply relocations (DT_REL + DT_JMPREL) */
    uint32_t rel_tables[2][2] = { {dt_rel, dt_relsz}, {dt_jmprel, dt_pltrelsz} };
    for (int t = 0; t < 2; t++) {
        uint32_t rbase = rel_tables[t][0], rsz = rel_tables[t][1];
        if (!rbase || !rsz) continue;
        for (uint32_t off = 0; off < rsz; off += 8u) {
            uint32_t r_offset = bcr_ld32(bcr_arena, BCR_LOAD_BASE + rbase + off);
            uint32_t r_info   = bcr_ld32(bcr_arena, BCR_LOAD_BASE + rbase + off + 4u);
            uint32_t r_type   = r_info & 0xFFu;
            uint32_t r_sym    = r_info >> 8;
            uint32_t where    = BCR_LOAD_BASE + r_offset;
            int32_t  addend   = (int32_t)bcr_ld32(bcr_arena, where);
            uint32_t S = 0;
            if (r_sym != 0) {
                uint32_t sym_a = BCR_LOAD_BASE + dt_symtab + r_sym * 16u;
                uint32_t st_name = bcr_ld32(bcr_arena, sym_a + 0);
                uint32_t st_val  = bcr_ld32(bcr_arena, sym_a + 4);
                uint16_t st_shndx = bcr_ld16(bcr_arena, sym_a + 14);
                const char *nm = st_name ? (const char *)(bcr_arena + BCR_LOAD_BASE + dt_strtab + st_name) : "";
                if (st_shndx != 0) {
                    S = BCR_LOAD_BASE + st_val;
                } else if (strcmp(nm, "__sF") == 0) {
                    if (!data_sF) data_sF = alloc_data_slot(0x200);
                    S = data_sF;
                } else if (strcmp(nm, "__stack_chk_guard") == 0) {
                    if (!data_guard) { data_guard = alloc_data_slot(16); bcr_st32(bcr_arena, data_guard, 0x5A5A5A5Au); }
                    S = data_guard;
                /* port64: in 32-bit bionic these are POINTER variables (const char *_ctype_;
                 * const short *_tolower_tab_/_toupper_tab_), so the GOT gets the address of a 4-byte
                 * slot that holds the table address - code dereferences twice. */
                } else if (strcmp(nm, "_ctype_") == 0) {
                    if (!data_ctype) { data_ctype = alloc_data_slot(272); ptr_ctype = alloc_data_slot(4); bcr_st32(bcr_arena, ptr_ctype, data_ctype); }
                    S = ptr_ctype;
                } else if (strcmp(nm, "_tolower_tab_") == 0) {
                    if (!data_tolower) { data_tolower = alloc_data_slot(528); ptr_tolower = alloc_data_slot(4); bcr_st32(bcr_arena, ptr_tolower, data_tolower); }
                    S = ptr_tolower;
                } else if (strcmp(nm, "_toupper_tab_") == 0) {
                    if (!data_toupper) { data_toupper = alloc_data_slot(528); ptr_toupper = alloc_data_slot(4); bcr_st32(bcr_arena, ptr_toupper, data_toupper); }
                    S = ptr_toupper;
                } else {
                    S = get_or_make_thunk(nm);
                }
            }
            if (r_type == 2u)       bcr_st32(bcr_arena, where, (uint32_t)((int32_t)S + addend));
            else if (r_type == 23u) bcr_st32(bcr_arena, where, (uint32_t)((int32_t)BCR_LOAD_BASE + addend));
            else if (r_type == 21u || r_type == 22u) bcr_st32(bcr_arena, where, S);
        }
    }

    init_bionic_ctype_tables(data_ctype, data_tolower, data_toupper);

    /* GL constant strings */
    g_gl_vendor   = alloc_data_slot(64); strcpy((char *)(bcr_arena + g_gl_vendor), "Qualcomm");
    g_gl_renderer = alloc_data_slot(64); strcpy((char *)(bcr_arena + g_gl_renderer), "Adreno (TM) 740");
    g_gl_version  = alloc_data_slot(64); strcpy((char *)(bcr_arena + g_gl_version), "OpenGL ES 3.2");
    g_gl_ext      = alloc_data_slot(16); strcpy((char *)(bcr_arena + g_gl_ext), "");

    /* Record DT_INIT_ARRAY */
    g_init_count = 0;
    if (dt_init_arr && dt_init_arrsz) {
        uint32_t n = dt_init_arrsz / 4u;
        for (uint32_t i = 0; i < n && g_init_count < 64; i++) {
            uint32_t fn = bcr_ld32(bcr_arena, BCR_LOAD_BASE + dt_init_arr + i * 4u);
            if (fn != 0 && fn != 0xFFFFFFFFu) g_init_array[g_init_count++] = fn;
        }
    }

    /* Set up main thread CPU */
    memset(&g_main_cpu, 0, sizeof(g_main_cpu));
    g_main_cpu.r[13] = BCR_STACK_BASE + BCR_STACK_SIZE - 0x100u;
    g_main_cpu.errno_guest = alloc_data_slot(16);
    g_main_cpu.tid = 1u;
    tls_cpu = &g_main_cpu;

    bcr_initialized = 1;
    pthread_mutex_unlock(&bcr_init_mtx);
    return 0;
}

int bcr_init(const char *so_path_override) {
    if (bcr_initialized) return 0;
    if (so_path_override && so_path_override[0]) {
        FILE *f = fopen(so_path_override, "rb");
        if (!f) { BCR_LOGE("Cannot open %s", so_path_override); return -1; }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *buf = (uint8_t *)malloc((size_t)sz);
        if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(buf); return -1; }
        fclose(f);
        int rc = bcr_init_from_bytes(buf, (size_t)sz);
        free(buf);
        return rc;
    }
    return bcr_init_from_bytes(bcr_embedded_elf, bcr_embedded_elf_size);
}

void bcr_run_constructors(void) {
    if (!bcr_initialized) bcr_init(NULL);
    if (bcr_ctors_ran) return;
    bcr_ctors_ran = 1;
    for (int i = 0; i < g_init_count; i++) {
        bcr_call_rva_u32(g_init_array[i], NULL, 0);
    }
}

BCRCpu *bcr_thread_cpu(void) {
    if (!bcr_initialized) bcr_init(NULL);
    if (!tls_cpu) {
        /* External host thread calling into library: allocate thread-local CPU + guest stack */
        BCRCpu *c = (BCRCpu *)calloc(1, sizeof(BCRCpu));
        pthread_mutex_lock(&g_sync_mtx);
        int idx = 0;
        for (int i = 0; i < BCR_MAX_THREADS; i++) {
            if (!g_threads[i].in_use) { idx = i; g_threads[i].in_use = 1; break; }
        }
        uint32_t tid = g_next_tid++;
        pthread_mutex_unlock(&g_sync_mtx);
        c->r[13] = BCR_THREAD_STACK_BASE + (uint32_t)(idx + 1) * BCR_THREAD_STACK_SIZE - 0x100u;
        c->errno_guest = alloc_data_slot(16);
        c->tid = tid;
        tls_cpu = c;
    }
    return tls_cpu;
}

uint32_t bcr_trap(BCRCpu *cpu, uint32_t rva, const char *desc) {
    BCR_LOGE("TRAP at RVA 0x%06x: %s (r0=0x%08x sp=0x%08x lr=0x%08x)",
             rva, desc, cpu->r[0], cpu->r[13], cpu->r[14]);
    abort();
    return BCR_SENTINEL;
}

/* =========================================================================
 * Flat Dispatch Loop
 * ========================================================================= */
uint32_t bcr_run(BCRCpu *cpu, uint32_t start_pc, uint32_t return_sentinel) {
    uint32_t pc = start_pc;
    uint8_t *arena = bcr_arena;
    for (;;) {
        if (__builtin_expect(pc == return_sentinel, 0)) {
            return cpu->r[0];
        }
        uint32_t addr = pc & ~1u;
        if (__builtin_expect(addr - BCR_LOAD_BASE < BCR_CODE_LIMIT, 1)) {
            uint32_t rva = addr - BCR_LOAD_BASE;
            BCRChunkFn fn = bcr_dispatch[rva >> 1];
            if (__builtin_expect(fn != NULL, 1)) {
                pc = fn(cpu, arena, pc);
                continue;
            }
            BCR_LOGE("Unmapped RVA jump: pc=0x%08x (rva=0x%06x, thumb=%u, lr=0x%08x, sp=0x%08x)",
                     pc, rva, pc & 1u, cpu->r[14], cpu->r[13]);
            abort();
        }
        if (addr - BCR_THUNK_BASE < BCR_THUNK_SIZE) {
            pc = exec_thunk(cpu, addr);
            continue;
        }
        BCR_LOGE("Invalid PC jump: pc=0x%08x (lr=0x%08x, sp=0x%08x)", pc, cpu->r[14], cpu->r[13]);
        abort();
    }
}

uint32_t bcr_export_addr(const char *name) {
    if (!bcr_initialized) bcr_init(NULL);
    for (int i = 0; i < g_num_exports; i++) {
        if (strcmp(g_exports[i].name, name) == 0) return g_exports[i].addr;
    }
    return 0;
}

uint64_t bcr_call_rva_u64(uint32_t target_pc, const uint32_t *args, int nargs) {
    BCRCpu *cpu = bcr_thread_cpu();
    uint32_t saved_sp = cpu->r[13];
    uint32_t saved_lr = cpu->r[14];
    uint32_t saved_callee[8];
    memcpy(saved_callee, &cpu->r[4], sizeof(saved_callee));

    int stack_args = nargs > 4 ? nargs - 4 : 0;
    uint32_t sp = (saved_sp - (uint32_t)(stack_args * 4)) & ~7u;
    for (int i = 0; i < nargs && i < 4; i++) cpu->r[i] = args[i];
    for (int i = 4; i < nargs; i++) bcr_st32(bcr_arena, sp + (uint32_t)((i - 4) * 4), args[i]);
    cpu->r[13] = sp;
    cpu->r[14] = BCR_SENTINEL;

    bcr_run(cpu, target_pc, BCR_SENTINEL);
    uint64_t ret = ((uint64_t)cpu->r[1] << 32) | cpu->r[0];

    memcpy(&cpu->r[4], saved_callee, sizeof(saved_callee));
    cpu->r[13] = saved_sp;
    cpu->r[14] = saved_lr;
    return ret;
}

uint32_t bcr_call_rva_u32(uint32_t target_pc, const uint32_t *args, int nargs) {
    return (uint32_t)bcr_call_rva_u64(target_pc, args, nargs);
}

#ifdef BCR_PROF
/* Measuring build only (-DBCR_PROF): time spent in export calls from the game, per 10 s window. */
static __thread int prof_depth;
static uint64_t prof_win_start, prof_calls, prof_ns, prof_lookup_ns, prof_ticks, prof_tick_ns, prof_tick_max;
static uint64_t prof_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#endif

uint64_t bcr_call_export_u64(const char *name, const uint32_t *args, int nargs) {
    if (!bcr_initialized) bcr_init(NULL);
    if (!bcr_ctors_ran && !getenv("BCR_NO_AUTO_INIT")) bcr_run_constructors();
#ifdef BCR_PROF
    int outer = prof_depth++ == 0;
    uint64_t t0 = outer ? prof_now() : 0;
#endif
    uint32_t addr = bcr_export_addr(name);
    if (!addr) {
        BCR_LOGE("Missing export: %s", name);
#ifdef BCR_PROF
        prof_depth--;
#endif
        return 0;
    }
#ifdef BCR_PROF
    uint64_t t1 = outer ? prof_now() : 0;
    uint64_t r = bcr_call_rva_u64(addr, args, nargs);
    prof_depth--;
    if (outer) {
        uint64_t t2 = prof_now();
        prof_calls++; prof_ns += t2 - t0; prof_lookup_ns += t1 - t0;
        if (strcmp(name, "BattleCoreEngineTick") == 0) {
            prof_ticks++; prof_tick_ns += t2 - t1; if (t2 - t1 > prof_tick_max) prof_tick_max = t2 - t1;
        }
        if (!prof_win_start) prof_win_start = t2;
        if (t2 - prof_win_start >= 10000000000ull) {
            BCR_LOGE("prof: 10s calls=%llu total=%.1fms lookup=%.1fms ticks=%llu tick_avg=%.1fus tick_max=%.1fus",
                     (unsigned long long)prof_calls, prof_ns / 1e6, prof_lookup_ns / 1e6, (unsigned long long)prof_ticks,
                     prof_ticks ? prof_tick_ns / 1e3 / prof_ticks : 0.0, prof_tick_max / 1e3);
            prof_win_start = t2; prof_calls = prof_ns = prof_lookup_ns = prof_ticks = prof_tick_ns = prof_tick_max = 0;
        }
    }
    return r;
#else
    return bcr_call_rva_u64(addr, args, nargs);
#endif
}

uint32_t bcr_call_export_u32(const char *name, const uint32_t *args, int nargs) {
    return (uint32_t)bcr_call_export_u64(name, args, nargs);
}
