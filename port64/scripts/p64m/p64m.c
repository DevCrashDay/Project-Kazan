/* port64: libp64m.so - a single-region heap for libunity.so.
 *
 * Unity 2017.4's UnityDefaultAllocator tracks every block it gets from malloc in a page table keyed
 * by the pointer's upper 32 bits, with room for only 5 distinct values (see PORT64.md section 17).
 * On real arm64 phones scudo spreads allocations over more than five 4 GiB regions, the lookup
 * returns -1 and Unity crashes in AllocationPage (first seen in JsonUtility.FromJson on an
 * Xperia / Snapdragon 8 Gen 3, Android 16). Emulators place memory differently and never hit it.
 *
 * patch-libunity.py renames libunity's imports malloc/free/realloc/calloc/memalign to the
 * same-length names below and points its libstdc++.so NEEDED slot at this library (which needs
 * libstdc++.so itself, so nothing libunity used from it is lost). Every allocation libunity makes
 * then comes from one 4 GiB-aligned reservation = one upper-32-bit value.
 * Pointers that are not ours (allocated by libc and handed to libunity) go back to libc.
 * The allocator is dlmalloc 2.8.6 in mspace mode (dl/malloc.c, Doug Lea, MIT-0 style licence).
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>
#include <pthread.h>
#include <android/log.h>

#define ONLY_MSPACES 1
#define MSPACES 1
#define USE_LOCKS 1
#define HAVE_MORECORE 0
#define HAVE_MMAP 0          /* the mspace lives entirely inside our reservation */
#define USE_DL_PREFIX 1
#define MALLOC_ALIGNMENT 16
#define FOOTERS 0
#define INSECURE 1
#define ABORT_ON_ASSERT_FAILURE 0
#include "dl/malloc.c"

#define P64M_REGION (4ull << 30)
static uint8_t *g_base;
static mspace g_ms;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

#include <malloc.h>  /* memalign */

static void p64m_init(void) {
    /* reserve 8 GiB, keep the 4 GiB-aligned half: every address in it has the same upper 32 bits */
    size_t want = 2 * P64M_REGION;
    uint8_t *r = mmap(NULL, want, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (r == MAP_FAILED) {
        __android_log_print(ANDROID_LOG_ERROR, "p64m", "reserve failed; libunity falls back to libc");
        return;
    }
    uintptr_t a = ((uintptr_t)r + P64M_REGION - 1) & ~(uintptr_t)(P64M_REGION - 1);
    uint8_t *base = (uint8_t *)a;
    if (base > r) munmap(r, (size_t)(base - r));
    uint8_t *end = r + want, *bend = base + P64M_REGION;
    if (end > bend) munmap(bend, (size_t)(end - bend));
    if (mprotect(base, P64M_REGION, PROT_READ | PROT_WRITE) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "p64m", "mprotect failed; libunity falls back to libc");
        munmap(base, P64M_REGION);
        return;
    }
    g_ms = create_mspace_with_base(base, P64M_REGION, 1);
    if (!g_ms) { munmap(base, P64M_REGION); return; }
    g_base = base;
    __android_log_print(ANDROID_LOG_INFO, "p64m", "libunity heap: %p..%p (one 4 GiB region)",
                        base, base + P64M_REGION);
}
static inline int ready(void) { pthread_once(&g_once, p64m_init); return g_ms != NULL; }
static inline int ours(const void *p) {
    return g_base && (const uint8_t *)p >= g_base && (const uint8_t *)p < g_base + P64M_REGION;
}

#define EXPORT __attribute__((visibility("default")))
/* names have the same length as the libc names they replace inside libunity's .dynstr */
EXPORT void *p64mlc(size_t n) {                 /* malloc */
    if (!ready()) return malloc(n);
    void *p = mspace_malloc(g_ms, n ? n : 1);
    return p ? p : malloc(n);
}
EXPORT void p64f(void *p) {                     /* free */
    if (!p) return;
    if (ours(p)) mspace_free(g_ms, p); else free(p);
}
EXPORT void *p64rall(void *p, size_t n) {       /* realloc */
    if (!p) return p64mlc(n);
    if (!ours(p)) return realloc(p, n);
    if (n == 0) { mspace_free(g_ms, p); return NULL; }
    void *q = mspace_realloc(g_ms, p, n);
    if (q) return q;
    /* region exhausted: move the block to libc (Unity may then see a new region; better than NULL) */
    size_t old = mspace_usable_size(p);
    q = malloc(n);
    if (q) { memcpy(q, p, old < n ? old : n); mspace_free(g_ms, p); }
    return q;
}
EXPORT void *p64cal(size_t c, size_t n) {       /* calloc */
    if (!ready()) return calloc(c, n);
    if (n && c > SIZE_MAX / n) return NULL;
    void *p = mspace_calloc(g_ms, c, n);
    return p ? p : calloc(c, n);
}
EXPORT void *p64malgn(size_t al, size_t n) {    /* memalign */
    if (!ready()) return memalign(al, n);
    void *p = mspace_memalign(g_ms, al, n ? n : 1);
    return p ? p : memalign(al, n);
}
