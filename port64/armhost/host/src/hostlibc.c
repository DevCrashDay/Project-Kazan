// armhost - host side of the import thunks. See hostlibc.h.

#include "hostlibc.h"
#include "armjni.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <time.h>
#include <utime.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <zlib.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif
#include <jni.h>
#include "alog.h"
#define LOG_TAG "armhost"
// Round 141: logcat plus the pullable log file, including the guest's own
// __android_log_print/__android_log_write output (Unity and Mono diagnostics).
#define LOGE(...) armhost_log(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// Round 246: the OpenSL ES sink creates a real android.media.AudioTrack through
// the same JNI bridge the guest uses (FMOD reaches AudioTrack.write this way).
JNIEnv *jnibridge_env(void);

// Registers belong to the guest thread running the call, not to the emulator.
#define GCPU (armhost_cpu)
// Round 155: the accepted-connection timing summary lives with the socket family
// far below, but close() is above it and must end a connection too.
static void sk_conn_finished(int fd, const char *why);
static int sk_conn_live_;
#define A0 (GCPU->arg[0])
#define A1 (GCPU->arg[1])
#define A2 (GCPU->arg[2])
#define A3 (GCPU->arg[3])
#define P0 ((void *)(uintptr_t)A0)
#define P1 ((void *)(uintptr_t)A1)
#define P2 ((void *)(uintptr_t)A2)
#define P3 ((void *)(uintptr_t)A3)
#define C0 ((const char *)(uintptr_t)A0)
#define C1 ((const char *)(uintptr_t)A1)
#define C2 ((const char *)(uintptr_t)A2)
#define C3 ((const char *)(uintptr_t)A3)
#define I0 ((int)A0)
#define I1 ((int)A1)
#define I2 ((int)A2)
#define I3 ((int)A3)
#define U0 ((uint32_t)A0)

// Arguments 5 and up live on the guest stack (AAPCS), just above sp at entry.
#define A4 (*(uint32_t *)(uintptr_t)(GCPU->sp))
#define A5 (*(uint32_t *)(uintptr_t)(GCPU->sp + 4))
#define A6 (*(uint32_t *)(uintptr_t)(GCPU->sp + 8))
#define A7 (*(uint32_t *)(uintptr_t)(GCPU->sp + 12))

// A 64-bit result goes back in r0:r1.
static void ret64(uint64_t v) {
    GCPU->ret = (uint32_t)v;
    GCPU->ret2 = (uint32_t)(v >> 32);
}

// ---------------------------------------------------------------------------
// data objects the guest imports
// ---------------------------------------------------------------------------

#define D_ERRNO      0x0000
// Round 128: one 4-byte errno cell per CPU (64 slots, table below). The single
// global cell at D_ERRNO stays as the fallback for a call with no CPU, but the
// guest now reads and writes its own thread's cell. 0x1400 is clear of D_CTYPE_TAB
// (0x1000..0x1101), the dlerror buffer at 0x1000 and jni.c's D_JNI (0x2000).
#define D_ERRNO_TAB  0x1400
#define D_ERRNO_SLOTS 64
#define D_STACKGUARD 0x0010
#define D_CTYPE      0x0100    // slot holding a pointer to the table
#define D_CTYPE_TAB  0x1000    // the 1 + 256 byte table itself
#define D_TOLOWER    0x0300
#define D_TOUPPER    0x0600
#define D_SF         0x0A00
#define D_STRBUF     0x0C00
#define D_LOCALE     0x0E00
#define D_PAGE_SIZE  0x0F00    // bionic's __page_size *variable* (4096)
#define D_ENVIRON    0x0F04    // environ[] (one NULL entry)
#define D_HERRNO     0x0F08    // round 138: __get_h_errno() cell (gethostbyname)

static uint32_t data_base(void) { return EMU_DATA_BASE; }
uint32_t emu_sf_addr(void) { return data_base() + D_SF; }

// Round 128: a per-thread errno cell. See emu.h (emu_cpu.errno_addr) and
// h_errno(); the slot number only has to be unique among live CPUs, and the
// table is 64 slots for 48 guest threads plus temporary delivery CPUs.
uint32_t host_errno_cell(uint32_t slot) {
    return data_base() + D_ERRNO_TAB + (slot % D_ERRNO_SLOTS) * 4u;
}

// The cell the running CPU writes to. Without a CPU (host_init and the few
// host-side callers) fall back to the old single cell at D_ERRNO.
static uint32_t guest_errno_cell(void) {
    emu_cpu *c = armhost_cpu;
    return (c && c->errno_addr) ? c->errno_addr : data_base() + D_ERRNO;
}

// Round 128 counters: every write, and how many were ENOENT/EINTR. A wrong cell
// (e.g. one shared again) shows up as a spin together with these numbers.
static uint64_t errno_sets_, errno_enoent_, errno_eintr_;

static void guest_set_errno(int e) {
    *(uint32_t *)(uintptr_t)guest_errno_cell() = (uint32_t)e;
    __sync_fetch_and_add(&errno_sets_, 1);
    if (e == ENOENT) __sync_fetch_and_add(&errno_enoent_, 1);
    else if (e == EINTR) __sync_fetch_and_add(&errno_eintr_, 1);
}

// After a host call that failed: publish the host's errno to the guest. Call it
// immediately, before any other host call can clobber errno.
static void guest_errno_from_host(void) {
    int e = errno;
    if (e) guest_set_errno(e);
}

// bionic's ctype flags (NetBSD lineage).
#define CT_U 0x01
#define CT_L 0x02
#define CT_D 0x04
#define CT_S 0x08
#define CT_P 0x10
#define CT_C 0x20
#define CT_X 0x40
#define CT_B 0x80

uint32_t host_data_symbol(emu *e, const char *name) {
    (void)e;
    // __errno is a *function* in bionic (`int *__errno(void)`), not a data
    // object: resolving it to the cell made every failed syscall in the guest
    // jump into the data block.

    if (!strcmp(name, "__stack_chk_guard")) return data_base() + D_STACKGUARD;
    // bionic exports the page size as a *variable* (4096) and `environ` as a
    // char**. Neither was in this table, so libmono's import of __page_size was
    // resolved to a code thunk and reading it returned the thunk's first
    // instruction 0xE12FFF1E (`bx lr`). Mono then believed its page size was an
    // ARM instruction, computed a 3.78 GB allocation from it and aborted - the
    // stall chased since round 65.
    if (!strcmp(name, "__page_size") || !strcmp(name, "__pagesize"))
        return data_base() + D_PAGE_SIZE;
    if (!strcmp(name, "environ") || !strcmp(name, "_environ"))
        return data_base() + D_ENVIRON;
    if (!strcmp(name, "_ctype_")) return data_base() + D_CTYPE;
    if (!strcmp(name, "_tolower_tab_")) return data_base() + D_TOLOWER;
    if (!strcmp(name, "_toupper_tab_")) return data_base() + D_TOUPPER;
    if (!strcmp(name, "__sF")) return data_base() + D_SF;
    return 0;
}

// pthread_once(once_control, init_routine): call init() exactly once. This has
// to be ARM, because it calls back into guest code and Unicorn is not
// re-entrant from a hook.
static const uint32_t kPthreadOnce[] = {
    0xE92D4010,  // push {r4, lr}
    0xE1A04001,  // mov  r4, r1
    0xE590C000,  // ldr  r12, [r0]
    0xE35C0000,  // cmp  r12, #0
    0x1A000002,  // bne  done
    0xE3A0C001,  // mov  r12, #1
    0xE580C000,  // str  r12, [r0]
    0xE12FFF34,  // blx  r4
    0xE3A00000,  // done: mov r0, #0
    0xE8BD8010,  // pop  {r4, pc}
};

// setjmp/longjmp: the guest's jmp_buf is bionic's 256-byte arm one, so the
// save/restore has to happen in ARM against that layout. Keeping r4-r11, sp, lr
// and the callee-saved VFP registers is what a longjmp has to put back.
static const uint32_t kSetjmp[] = {
    0xE8800FF0,  // stm  r0, {r4-r11}
    0xE580D020,  // str  sp, [r0, #32]
    0xE580E024,  // str  lr, [r0, #36]
    0xE280C028,  // add  r12, r0, #40
    0xEC8C8B10,  // vstmia r12, {d8-d15}
    0xE3A00000,  // mov  r0, #0
    0xE12FFF1E,  // bx   lr
};

// void longjmp(jmp_buf env, int value): value 0 must come back as 1.
static const uint32_t kLongjmp[] = {
    0xE8900FF0,  // ldm  r0, {r4-r11}
    0xE590D020,  // ldr  sp, [r0, #32]
    0xE590C024,  // ldr  r12, [r0, #36]
    0xE280E028,  // add  lr, r0, #40
    0xEC9E8B10,  // vldmia lr, {d8-d15}
    0xE1A00001,  // mov  r0, r1
    0xE3500000,  // cmp  r0, #0
    0x03A00001,  // moveq r0, #1
    0xE12FFF1C,  // bx   r12
};

const void *host_code_thunk(const char *name, uint32_t *len) {
    if (!strcmp(name, "pthread_once")) {
        *len = (uint32_t)sizeof kPthreadOnce;
        return kPthreadOnce;
    }
    if (!strcmp(name, "setjmp") || !strcmp(name, "_setjmp") ||
        !strcmp(name, "sigsetjmp") || !strcmp(name, "__sigsetjmp")) {
        *len = (uint32_t)sizeof kSetjmp;
        return kSetjmp;
    }
    if (!strcmp(name, "longjmp") || !strcmp(name, "_longjmp") ||
        !strcmp(name, "siglongjmp") || !strcmp(name, "__longjmp_chk")) {
        *len = (uint32_t)sizeof kLongjmp;
        return kLongjmp;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// softfp helpers: ARM passes floats in core registers as raw bit patterns
// ---------------------------------------------------------------------------

static float bits_to_f32(uint32_t w) {
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static uint32_t f32_to_bits(float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

static double words_to_f64(uint32_t lo, uint32_t hi) {
    uint64_t w = ((uint64_t)hi << 32) | lo;
    double d;
    memcpy(&d, &w, 8);
    return d;
}

static void f64_to_words(double d, uint32_t *lo, uint32_t *hi) {
    uint64_t w;
    memcpy(&w, &d, 8);
    *lo = (uint32_t)w;
    *hi = (uint32_t)(w >> 32);
}

static uint32_t ret_f32(emu *e, float f) { return GCPU->ret = f32_to_bits(f); }
static uint32_t ret_f64(emu *e, double d) {
    f64_to_words(d, &GCPU->ret, &GCPU->ret2);
    return GCPU->ret;
}
static double arg_f64(emu *e, int i) { return words_to_f64(GCPU->arg[i], GCPU->arg[i + 1]); }

// ---------------------------------------------------------------------------
// formatting: we cannot hand a guest va_list to the host, so the conversion is
// replayed argument by argument and each one is formatted by the host snprintf
// ---------------------------------------------------------------------------

typedef struct {
    emu *e;
    int mode;        // 0 = registers/stack, 1 = guest va_list in memory
    int idx;         // word index for mode 0
    uint32_t p;      // pointer for mode 1
} gva;

// A format string that is not a readable guest string would be walked as text
// and crash the host, so it is checked first.
// Round 136: the scan used to stop after 4096 bytes and reject anything without a
// NUL inside that window. libunity.so embeds the whole machine.config as one
// NUL-terminated string (~27.6 KiB at 0xbf049be8), so *every* probe of it failed
// and the caller saw an empty string. The arena is mapped read/write in full, so
// the scan can cover the whole remaining range; the cap is only a sanity bound
// against a wild pointer into a huge unmapped-looking span, not a string limit.
#define GUEST_STR_SCAN_MAX (1024u * 1024u)
static int fmt_ok(const char *fmt) {
    if (!fmt) return 0;
    emu *e = GCPU ? GCPU->e : 0;
    if (!e || !e->arena) return 1;
    uint32_t a = (uint32_t)(uintptr_t)fmt;
    uint32_t base = (uint32_t)(uintptr_t)e->arena;
    if (a < base || a >= base + e->arena_size) return 0;
    size_t lim = base + e->arena_size - a;
    if (lim > GUEST_STR_SCAN_MAX) lim = GUEST_STR_SCAN_MAX;
    return memchr(fmt, 0, lim) != 0;
}

// Everything the guest can legitimately point at lives in the arena (modules,
// heap, stacks, data), so a %s argument outside it is a mis-sized argument and
// must not be handed to strlen().
static int guest_ptr_ok(uint32_t a) {
    emu *e = GCPU ? GCPU->e : 0;
    if (!a || !e || !e->arena) return 0;
    uint32_t base = (uint32_t)(uintptr_t)e->arena;
    return a >= base && a < base + e->arena_size;
}

// A NUL-terminated guest string: inside the arena, with the terminator inside the
// scanned range. Anything else must not reach the host str* functions - a bad
// pointer there takes the whole process down instead of one frame.
// Round 136: this had the same 4096-byte cap as fmt_ok, and it is the reason the
// game's boot failed: `strlen(0xbf049be8)` (libunity's embedded machine.config,
// ~27.6 KiB) was rejected, returned 0, and System.Configuration then parsed an
// empty XML document (`XmlException: Document element did not appear. Line 1,
// position 1`). See the header of this round's report for the log evidence.
static int guest_str_ok(uint32_t a) {
    emu *e = GCPU ? GCPU->e : 0;
    if (!a || !e || !e->arena) return 0;
    uint32_t base = (uint32_t)(uintptr_t)e->arena, lim = base + e->arena_size;
    if (a < base || a >= lim) return 0;
    size_t n = lim - a;
    if (n > GUEST_STR_SCAN_MAX) n = GUEST_STR_SCAN_MAX;
    return memchr((const void *)(uintptr_t)a, 0, n) != 0;
}

// A guest memory range that can actually be touched. Bulk memory calls are the
// most dangerous host entry points: one truncated length and the process dies
// writing past the arena.
//
// Round 151: this only checked the *upper* bound, so an address below the arena
// base (a stale stack slot, or a wild pointer such as 0xb37ccd) passed the check
// and the host dereferenced it. That is exactly how round 150's caller probe
// killed itself. Both bounds are checked now.
static int guest_range_ok(uint32_t a, uint32_t n) {
    emu *e = GCPU ? GCPU->e : 0;
    if (!e || !e->arena) return 1;
    uint32_t base = (uint32_t)(uintptr_t)e->arena, lim = base + e->arena_size;
    if (!a || a < base || a >= lim) return 0;
    return n <= lim - a;
}

// Round 133: used by the nanosleep ABI probe (before their definitions below).
static uint32_t module_base_of(emu *e, const char *want);
static uint32_t u32_at(uint32_t a);

// Reports a bulk copy whose destination is inside a guest stack frame. Defined
// with the memory functions further down.
static void note_stack_copy(const char *what, uint32_t dst, uint32_t src,
                            uint32_t n);

static uint32_t gva_word(gva *v) {
    if (v->mode) {
        uint32_t w;
        memcpy(&w, (const void *)(uintptr_t)v->p, 4);
        v->p += 4;
        return w;
    }
    uint32_t w;
    if (v->idx < 4) return GCPU->arg[v->idx++];
    w = *(const uint32_t *)(uintptr_t)(GCPU->sp + (uint32_t)(v->idx - 4) * 4);
    v->idx++;
    return w;
}

static uint64_t gva_dword(gva *v) {
    if (v->mode) {
        while (v->p & 7) v->p += 4;
        uint64_t w;
        memcpy(&w, (const void *)(uintptr_t)v->p, 8);
        v->p += 8;
        return w;
    }
    if (v->idx & 1) v->idx++;
    uint64_t lo = gva_word(v);
    uint64_t hi = gva_word(v);
    return (hi << 32) | lo;
}

static double gva_double(gva *v) {
    uint64_t w = gva_dword(v);
    double d;
    memcpy(&d, &w, 8);
    return d;
}

static long long gva_i64(gva *v) {
    uint64_t w = gva_dword(v);
    return (long long)w;
}

// Formats `fmt` into `out`. Returns the number of characters that would have
// been written (like snprintf).
static int gvformat(gva *v, char *out, int outsz, const char *fmt) {
    int written = 0;
    char tmp[512];
    const char *s = fmt;
    while (*s) {
        if (*s != '%') {
            if (written < outsz - 1) out[written] = *s;
            written++; s++;
            continue;
        }
        const char *start = s++;
        if (*s == '%') {
            if (written < outsz - 1) out[written] = '%';
            written++; s++;
            continue;
        }
        char flags[8]; int nf = 0;
        while (*s && strchr("-+ #0'", *s) && nf < 7) flags[nf++] = *s++;
        flags[nf] = 0;
        char width[16]; int nw = 0;
        if (*s == '*') { int w = (int)gva_word(v); nw = snprintf(width, sizeof width, "%d", w); s++; }
        else while (*s && isdigit((unsigned char)*s) && nw < 15) width[nw++] = *s++;
        width[nw] = 0;
        char prec[16]; int np = 0;
        if (*s == '.') {
            prec[np++] = *s++;
            if (*s == '*') { int p = (int)gva_word(v); np += snprintf(prec + np, sizeof prec - np, "%d", p); s++; }
            else while (*s && isdigit((unsigned char)*s) && np < 15) prec[np++] = *s++;
        }
        prec[np] = 0;
        int len = 0;   // 0 none, 1 h, 2 hh, 3 l, 4 ll, 5 z, 6 j, 7 t, 8 L
        if (*s == 'h') { len = (s[1] == 'h') ? 2 : 1; s += len; }
        else if (*s == 'l') { len = (s[1] == 'l') ? 4 : 3; s += (len == 4) ? 2 : 1; }
        else if (*s == 'z') { len = 5; s++; }
        else if (*s == 'j') { len = 6; s++; }
        else if (*s == 't') { len = 7; s++; }
        else if (*s == 'L') { len = 8; s++; }
        if (!*s) break;
        char conv = *s++;
        char spec[64];
        snprintf(spec, sizeof spec, "%%%s%s%s%s%c", flags, width, prec,
                 (len == 4) ? "ll" : "", conv);
        int n = 0;
        switch (conv) {
            case 'd': case 'i': {
                if (len == 4) n = snprintf(tmp, sizeof tmp, spec, gva_i64(v));
                else n = snprintf(tmp, sizeof tmp, spec, (int)gva_word(v));
                break;
            }
            case 'o': case 'u': case 'x': case 'X': {
                if (len == 4) n = snprintf(tmp, sizeof tmp, spec,
                                           (unsigned long long)gva_i64(v));
                else n = snprintf(tmp, sizeof tmp, spec, (unsigned)gva_word(v));
                break;
            }
            case 'c': n = snprintf(tmp, sizeof tmp, spec, (int)gva_word(v)); break;
            case 's': {
                uint32_t sp = gva_word(v);
                int ok = sp == 0;
                if (sp) {
                    emu *ge = GCPU ? GCPU->e : 0;
                    if (ge && ge->arena && guest_ptr_ok(sp)) {
                        // The string must also terminate inside the arena: a
                        // pointer near its end otherwise walks off the mapping.
                        uint32_t end = (uint32_t)(uintptr_t)ge->arena + ge->arena_size;
                        size_t lim = end > sp ? (size_t)(end - sp) : 0;
                        if (lim > 65535) lim = 65535;
                        ok = lim && memchr((const void *)(uintptr_t)sp, 0, lim) != 0;
                    }
                }
                if (!ok) {
                    LOGE("printf: %%s argument %#x is not a guest string (fmt \"%s\")",
                         sp, fmt ? fmt : "?");
                    n = snprintf(tmp, sizeof tmp, "(badpt %#x)", sp);
                } else {
                    n = snprintf(tmp, sizeof tmp, spec, (const char *)(uintptr_t)sp);
                }
                break;
            }
            case 'p': n = snprintf(tmp, sizeof tmp, spec,
                                   (void *)(uintptr_t)gva_word(v)); break;
            case 'n': *(int *)(uintptr_t)gva_word(v) = written; continue;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a':
            case 'A': {
                double d = gva_double(v);
                n = snprintf(tmp, sizeof tmp, spec, d);
                break;
            }
            default:
                n = snprintf(tmp, sizeof tmp, "%%%c", conv);
                break;
        }
        if (n < 0) n = 0;
        if (n > (int)sizeof tmp - 1) n = (int)sizeof tmp - 1;
        for (int i = 0; i < n; i++) {
            if (written < outsz - 1) out[written] = tmp[i];
            written++;
        }
        (void)start;
    }
    if (outsz > 0) out[written < outsz ? written : outsz - 1] = 0;
    return written;
}

// ---------------------------------------------------------------------------
// I/O accounting (round 134)
//
// Round 133 measured the scene load at ~18 inflates/s while cpu 3 issued only
// ~5.5 freads/s, and nothing in the dump could say whether that is *our* file
// layer being slow (a re-open, a re-decompress or a re-scan per read) or the
// guest simply asking slowly. Every file handler now charges its own wall time
// and byte count to the descriptor it served and to the path that descriptor was
// opened on, so the 4 s dump answers it with numbers instead of a guess.
//
// The accounting is deliberately trivial - one clock_gettime either side of the
// host call - because it must not become the thing it is measuring. The lock is
// taken only around counter updates and never across a blocking call, so the dump
// thread can read the table while a loader thread is parked in read().
// ---------------------------------------------------------------------------

#define IO_MAX_FD   128
#define IO_MAX_PATH 64
#define IO_PATH_LEN 72

#define IO_OPEN  0
#define IO_READ  1
#define IO_FREAD 2
#define IO_LSEEK 3

typedef struct {
    uint64_t nopen, nread, nfread, nlseek;   // calls this fd/path served
    uint64_t bytes;                          // bytes handed to the guest
    uint64_t ns;                             // wall time inside our handlers
    uint64_t max_ns;                         // worst single call
} io_ctr;

typedef struct {
    int used, open_now, fd;
    char path[IO_PATH_LEN];
    io_ctr c;
} io_fd_entry;

typedef struct {
    int used;
    char path[IO_PATH_LEN];
    io_ctr c;
} io_path_entry;

static io_fd_entry g_io_fd[IO_MAX_FD];
static io_path_entry g_io_path[IO_MAX_PATH];
static int g_io_path_n;
static io_ctr g_io_total;
static uint64_t g_io_opendir, g_io_readdir, g_io_unattributed;
static pthread_mutex_t g_io_lock = PTHREAD_MUTEX_INITIALIZER;

static int64_t io_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void io_count(io_ctr *c, int kind, uint64_t bytes, int64_t ns) {
    switch (kind) {
    case IO_OPEN: c->nopen++; break;
    case IO_READ: c->nread++; c->bytes += bytes; break;
    case IO_FREAD: c->nfread++; c->bytes += bytes; break;
    case IO_LSEEK: c->nlseek++; break;
    }
    if (ns < 0) ns = 0;
    c->ns += (uint64_t)ns;
    if ((uint64_t)ns > c->max_ns) c->max_ns = (uint64_t)ns;
}

static io_path_entry *io_path_find(const char *path, int create) {
    for (int i = 0; i < g_io_path_n; i++)
        if (!strcmp(g_io_path[i].path, path)) return &g_io_path[i];
    if (!create || g_io_path_n >= IO_MAX_PATH) return 0;
    io_path_entry *p = &g_io_path[g_io_path_n++];
    memset(p, 0, sizeof *p);
    p->used = 1;
    snprintf(p->path, sizeof p->path, "%.*s", IO_PATH_LEN - 1, path);
    return p;
}

static void io_record(int fd, int kind, uint64_t bytes, int64_t ns) {
    pthread_mutex_lock(&g_io_lock);
    io_count(&g_io_total, kind, bytes, ns);
    if (fd >= 0 && fd < IO_MAX_FD) {
        io_fd_entry *f = &g_io_fd[fd];
        if (!f->used) {
            memset(f, 0, sizeof *f);
            f->used = 1;
            f->fd = fd;
        }
        io_count(&f->c, kind, bytes, ns);
        if (f->path[0]) {
            io_path_entry *p = io_path_find(f->path, 1);
            if (p) io_count(&p->c, kind, bytes, ns);
        }
    } else {
        g_io_unattributed++;
    }
    pthread_mutex_unlock(&g_io_lock);
}

// Called after a successful open/fopen: this descriptor now belongs to `path`.
// Reusing a descriptor starts the fd counters again (they describe that fd's
// current file); the path table keeps the whole run's per-file totals.
static void io_record_open(int fd, const char *path, int64_t ns) {
    pthread_mutex_lock(&g_io_lock);
    io_count(&g_io_total, IO_OPEN, 0, ns);
    if (fd >= 0 && fd < IO_MAX_FD) {
        io_fd_entry *f = &g_io_fd[fd];
        memset(f, 0, sizeof *f);
        f->used = 1;
        f->open_now = 1;
        f->fd = fd;
        if (path) snprintf(f->path, sizeof f->path, "%.*s", IO_PATH_LEN - 1, path);
        io_count(&f->c, IO_OPEN, 0, ns);
        if (f->path[0]) {
            io_path_entry *p = io_path_find(f->path, 1);
            if (p) io_count(&p->c, IO_OPEN, 0, ns);
        }
    } else {
        g_io_unattributed++;
    }
    pthread_mutex_unlock(&g_io_lock);
}

static void io_record_close(int fd) {
    pthread_mutex_lock(&g_io_lock);
    if (fd >= 0 && fd < IO_MAX_FD && g_io_fd[fd].used) g_io_fd[fd].open_now = 0;
    pthread_mutex_unlock(&g_io_lock);
}

// The fd behind a guest FILE*, for handlers that only see the stream.
static int io_fd_of(FILE *f) { return f ? fileno(f) : -1; }

// The round-134 I/O table: one line of run totals with the delta since the last
// dump (which is what turns "18 inflates/s" into a measured rate), then the 8
// paths and 8 descriptors that consumed the most handler time. If the loader is
// crawling because *our* file layer is slow, one path's `t=` grows while the call
// count does not; if the guest is asking slowly, `t=` per call stays small and the
// counts are what is small.
void hostlibc_io_dump(void) {
    io_ctr tot, prev;
    uint64_t n_opendir, n_readdir, n_unattrib;
    struct { char path[IO_PATH_LEN]; io_ctr c; } top[8];
    struct { int fd, open_now; char path[IO_PATH_LEN]; io_ctr c; } topfd[8];
    int ntop = 0, nfd = 0;
    int64_t now = io_now_ns();
    static io_ctr prev_tot;
    static int64_t prev_ns;

    pthread_mutex_lock(&g_io_lock);
    tot = g_io_total;
    n_opendir = g_io_opendir;
    n_readdir = g_io_readdir;
    n_unattrib = g_io_unattributed;
    for (int i = 0; i < g_io_path_n; i++) {
        io_ctr c = g_io_path[i].c;
        if (!c.nopen && !c.nread && !c.nfread && !c.nlseek) continue;
        // insertion sort into the 8 largest by time spent
        int at = ntop < 8 ? ntop++ : 8;
        while (at > 0 && top[at - 1].c.ns < c.ns) {
            if (at < 8) top[at] = top[at - 1];
            at--;
        }
        if (at < 8) {
            snprintf(top[at].path, sizeof top[at].path, "%s", g_io_path[i].path);
            top[at].c = c;
        }
    }
    for (int i = 0; i < IO_MAX_FD; i++) {
        io_fd_entry *f = &g_io_fd[i];
        if (!f->used) continue;
        io_ctr c = f->c;
        int at = nfd < 8 ? nfd++ : 8;
        while (at > 0 && topfd[at - 1].c.ns < c.ns) {
            if (at < 8) topfd[at] = topfd[at - 1];
            at--;
        }
        if (at < 8) {
            topfd[at].fd = f->fd;
            topfd[at].open_now = f->open_now;
            snprintf(topfd[at].path, sizeof topfd[at].path, "%s", f->path);
            topfd[at].c = c;
        }
    }
    prev = prev_tot;
    pthread_mutex_unlock(&g_io_lock);

    int64_t dt_ns = prev_ns ? now - prev_ns : 0;
    double freads_per_s = dt_ns > 0 ? (double)(tot.nfread - prev.nfread) * 1e9 / (double)dt_ns : 0;
    uint64_t d_us = (tot.ns - prev.ns) / 1000;
    uint64_t tot_us = tot.ns / 1000;
    LOGE("io: open=%llu read=%llu fread=%llu lseek=%llu bytes=%llu KiB "
         "handler=%llu us max=%llu us | unattributed=%llu opendir=%llu readdir=%llu "
         "| since last dump %lld ms: open=+%llu read=+%llu fread=+%llu lseek=+%llu "
         "bytes=+%llu handler=+%llu us = %.2f%% of wall (%.2f fread/s, %.1f us/fread)",
         (unsigned long long)tot.nopen, (unsigned long long)tot.nread,
         (unsigned long long)tot.nfread, (unsigned long long)tot.nlseek,
         (unsigned long long)(tot.bytes >> 10), (unsigned long long)tot_us,
         (unsigned long long)(tot.max_ns / 1000), (unsigned long long)n_unattrib,
         (unsigned long long)n_opendir, (unsigned long long)n_readdir,
         (long long)(dt_ns / 1000000),
         (unsigned long long)(tot.nopen - prev.nopen),
         (unsigned long long)(tot.nread - prev.nread),
         (unsigned long long)(tot.nfread - prev.nfread),
         (unsigned long long)(tot.nlseek - prev.nlseek),
         (unsigned long long)((tot.bytes - prev.bytes) >> 10),
         (unsigned long long)d_us,
         dt_ns > 0 ? 100.0 * (double)d_us * 1000.0 / (double)dt_ns : 0.0,
         freads_per_s,
         (tot.nfread > prev.nfread) ? (double)d_us / (double)(tot.nfread - prev.nfread) : 0.0);
    for (int half = 0; half < 2; half++) {
        char line[900];
        int off = 0, lo = half * 4, hi = lo + 4;
        if (lo >= ntop) break;
        for (int i = lo; i < hi && i < ntop && off < (int)sizeof line - 180; i++) {
            off += snprintf(line + off, sizeof line - off,
                            "\"%s\" o=%llu r=%llu fr=%llu ls=%llu b=%lluKi t=%llu us "
                            "(max %llu us) | ", top[i].path,
                            (unsigned long long)top[i].c.nopen,
                            (unsigned long long)top[i].c.nread,
                            (unsigned long long)top[i].c.nfread,
                            (unsigned long long)top[i].c.nlseek,
                            (unsigned long long)(top[i].c.bytes >> 10),
                            (unsigned long long)(top[i].c.ns / 1000),
                            (unsigned long long)(top[i].c.max_ns / 1000));
            if (off >= (int)sizeof line) off = (int)sizeof line - 1;
        }
        line[off < (int)sizeof line ? off : (int)sizeof line - 1] = 0;
        LOGE("io top paths #%d: %s", half + 1, line);
    }
    for (int half = 0; half < 2; half++) {
        char line[900];
        int off = 0, lo = half * 4, hi = lo + 4;
        if (lo >= nfd) break;
        for (int i = lo; i < hi && i < nfd && off < (int)sizeof line - 180; i++) {
            off += snprintf(line + off, sizeof line - off,
                            "fd %d \"%s\"%s o=%llu r=%llu fr=%llu ls=%llu b=%lluKi "
                            "t=%llu us | ", topfd[i].fd, topfd[i].path,
                            topfd[i].open_now ? "" : "(closed)",
                            (unsigned long long)topfd[i].c.nopen,
                            (unsigned long long)topfd[i].c.nread,
                            (unsigned long long)topfd[i].c.nfread,
                            (unsigned long long)topfd[i].c.nlseek,
                            (unsigned long long)(topfd[i].c.bytes >> 10),
                            (unsigned long long)(topfd[i].c.ns / 1000));
            if (off >= (int)sizeof line) off = (int)sizeof line - 1;
        }
        line[off < (int)sizeof line ? off : (int)sizeof line - 1] = 0;
        LOGE("io top fds #%d: %s", half + 1, line);
    }
    prev_tot = tot;
    prev_ns = now;
}

// ---------------------------------------------------------------------------
// stdio
//
// The guest must not see a host FILE*: bionic's FILE is a 32-bit structure and
// library code reads fields out of it (the engine, for one, reads the fd at
// offset 0x0e). So every stream gets a guest-side struct in the arena, and a
// table maps it back to the host stream.
// ---------------------------------------------------------------------------

#define SF_COUNT 3
#define SF_SIZE  128
#define GF_MAX   256
#define GF_SIZE  128

static struct { uint32_t guest; FILE *host; } g_files[GF_MAX];

static FILE *xlate(emu *e, uint32_t fp) {
    uint32_t sf = emu_sf_addr();
    (void)e;
    if (!fp) return 0;
    if (fp >= sf && fp < sf + SF_COUNT * SF_SIZE) {
        uint32_t i = (fp - sf) / SF_SIZE;
        return i == 0 ? stdin : (i == 1 ? stdout : stderr);
    }
    for (int i = 0; i < GF_MAX; i++)
        if (g_files[i].guest == fp) return g_files[i].host;
    LOGE("stdio: %#x is not a stream we handed out", fp);
    return 0;
}

// Creates the guest-side FILE for a host stream and returns its address.
static uint32_t gfile_new(emu *e, FILE *host) {
    if (!host) return 0;
    uint32_t g = emu_alloc(e, GF_SIZE);
    if (!g) return 0;
    memset((void *)(uintptr_t)g, 0, GF_SIZE);
    int fd = fileno(host);
    *(int16_t *)(uintptr_t)(g + 0x0e) = (int16_t)fd;          // _file
    *(int16_t *)(uintptr_t)(g + 0x0c) = (int16_t)0x0008;      // _flags
    for (int i = 0; i < GF_MAX; i++) {
        if (!g_files[i].guest) {
            g_files[i].guest = g;
            g_files[i].host = host;
            return g;
        }
    }
    return 0;
}

static void gfile_forget(uint32_t guest) {
    for (int i = 0; i < GF_MAX; i++)
        if (g_files[i].guest == guest) { g_files[i].guest = 0; g_files[i].host = 0; }
}

// --- round 136: the *.config surface ---------------------------------------
//
// The game's own log says `[TekkenOffline] boot failed: System.TypeInitialization
// Exception ... ---> System.Configuration.ConfigurationErrorsException: Error
// Initializing the configuration system. ---> System.Xml.XmlException: Document
// element did not appear.  Line 1, position 1.` - something was parsed as an XML
// document with no root element, i.e. an empty stream. Round 135 showed only three
// APK-internal `*.config` opens and could not say which stream that was, because a
// successful open was not logged at all and a failed one only said "the guest will
// see an empty file" (it does not - it gets the failure). Every config-path file
// operation is now logged with its result, errno and the size the guest sees; a
// successful open also logs the first 64 bytes and the first reads on that
// descriptor, so the empty document can be attributed to a file, to a 0-byte
// created file, or to a Mono-side default.
#define CFG_FDS 16
#define CFG_READ_LOGS 6
static struct { int fd; char path[192]; int reads; } cfg_fd_[CFG_FDS];
static int cfg_nfd_;
static unsigned cfg_open_, cfg_open_ok_, cfg_open_zero_, cfg_fopen_, cfg_stat_,
                cfg_access_, cfg_read_, cfg_read_bytes_;
static int cfg_zero_logged_;
// Round 136: the longest guest string strlen() measured, and where it was. The
// machine.config that libunity embeds is the case that matters: round 135's
// 4096-byte probe cap made it a zero-length string.
static size_t strlen_max_len_;
static uint32_t strlen_max_addr_;
static int strlen_max_logged_;

static int config_path(const char *p) {
    if (!p) return 0;
    const char *b = strrchr(p, '/');
    b = b ? b + 1 : p;
    size_t n = strlen(b);
    if (n >= 7 && !strcmp(b + n - 7, ".config")) return 1;   // *.config
    if (strstr(b, ".config.")) return 1;                     // *.config.*
    if (strstr(b, "machine.config")) return 1;
    return 0;
}

// Renders up to `max` bytes of a buffer for a log line: printable ASCII verbatim,
// everything else as \xNN; stops at the first NUL so an empty file reads "".
static void cfg_quote(const unsigned char *p, int n, char *out, size_t cap) {
    size_t o = 0;
    if (cap < 8) return;
    out[o++] = '"';
    for (int i = 0; i < n && p[i] && o + 5 < cap; i++) {
        unsigned char c = p[i];
        if (c >= 32 && c < 127 && c != '"' && c != '\\') out[o++] = (char)c;
        else o += (size_t)snprintf(out + o, cap - o, "\\x%02x", c);
    }
    out[o++] = '"';
    out[o] = 0;
}

static int cfg_fd_slot(int fd) {
    for (int i = 0; i < cfg_nfd_; i++)
        if (cfg_fd_[i].fd == fd) return i;
    return -1;
}

// Called after open()/fopen() on a config path. `fd < 0` is the failure case and
// `err` its errno. Never reads anything for a 0-byte file: the point is to prove
// the stream was empty.
static void config_open_result(const char *path, const char *alt, int fd, int err) {
    cfg_open_++;
    long long size = -1;
    char first[6 * 64 + 8] = "";
    if (fd >= 0) {
        cfg_open_ok_++;
        struct stat st;
        if (fstat(fd, &st) == 0) size = (long long)st.st_size;
        if (size == 0) {
            cfg_open_zero_++;
            if (cfg_zero_logged_ < 8) {
                cfg_zero_logged_++;
                LOGE("config: ZERO-BYTE stream opened: %s(=\"%s\", fd=%d) - this is "
                     "the shape System.Xml reports as \"Document element did not "
                     "appear. Line 1, position 1\"",
                     alt ? "redirected" : "path", alt ? alt : path, fd);
            }
        } else if (size > 0) {
            unsigned char hdr[64];
            ssize_t r = pread(fd, hdr, sizeof hdr, 0);
            if (r > 0) cfg_quote(hdr, (int)r, first, sizeof first);
        }
        if (cfg_nfd_ < CFG_FDS) {
            cfg_fd_[cfg_nfd_].fd = fd;
            cfg_fd_[cfg_nfd_].reads = 0;
            snprintf(cfg_fd_[cfg_nfd_].path, sizeof cfg_fd_[0].path, "%s",
                     alt ? alt : (path ? path : "?"));
            cfg_nfd_++;
        }
    }
    LOGE("config open: \"%s\"%s%s%s -> fd=%d errno=%d size=%lld%s%s%s",
         path ? path : "(null)", alt ? " [redirected to " : "",
         alt ? alt : "", alt ? "]" : "", fd, err, size,
         fd < 0 ? " (the guest gets the failure, not a 0-byte file)" : "",
         first[0] ? " first64=" : "", first);
}

static void config_note_read(int fd, uint32_t want, int got, const void *buf) {
    int i = cfg_fd_slot(fd);
    if (i < 0) return;
    cfg_read_++;
    if (got > 0) cfg_read_bytes_ += (uint32_t)got;
    if (cfg_fd_[i].reads >= CFG_READ_LOGS) return;
    cfg_fd_[i].reads++;
    char q[6 * 64 + 8] = "";
    if (got > 0 && buf) cfg_quote((const unsigned char *)buf, got < 64 ? got : 64, q, sizeof q);
    LOGE("config read: \"%s\" fd=%d want=%u -> %d bytes%s%s", cfg_fd_[i].path, fd, want,
         got, q[0] ? " first64=" : "", q);
}

void hostlibc_config_report(void) {
    if (!cfg_open_ && !cfg_fopen_ && !cfg_stat_ && !cfg_access_) {
        LOGE("config: no config-path file operation this run");
    } else {
        LOGE("config: opens=%u (ok=%u zero-byte=%u, %u via fopen) stat=%u access=%u | "
             "reads=%u bytes=%u on %d tracked fd(s)",
             cfg_open_, cfg_open_ok_, cfg_open_zero_, cfg_fopen_, cfg_stat_, cfg_access_,
             cfg_read_, cfg_read_bytes_, cfg_nfd_);
    }
    if (strlen_max_len_)
        LOGE("config: longest guest strlen %zu bytes at %#x (a >4096-byte string is "
             "measured; round 135 made it 0)", strlen_max_len_, strlen_max_addr_);
}

static uint32_t h_fopen(emu *e) {
    FILE *f;
    if (e->trace) LOGE("fopen(\"%s\", \"%s\")", C0 ? C0 : "(null)", C1 ? C1 : "(null)");
    int cfg = config_path(C0);
    int64_t t0 = io_now_ns();
    f = fopen(C0, C1);
    int64_t dt = io_now_ns() - t0;
    int open_errno = errno;
    if (!f) guest_errno_from_host();
    uint32_t g = gfile_new(e, f);
    if (f) io_record_open(io_fd_of(f), C0, dt);
    if (cfg) {
        cfg_fopen_++;
        config_open_result(C0, 0, f ? io_fd_of(f) : -1, f ? 0 : open_errno);
    }
    if (e->trace) LOGE("  -> host %p guest %#x", (void *)f, g);
    return g;
}

static uint32_t h_fdopen(emu *e) {
    int64_t t0 = io_now_ns();
    FILE *f = fdopen(I0, C1);
    int64_t dt = io_now_ns() - t0;
    if (!f) guest_errno_from_host();
    if (f) io_record_open(io_fd_of(f), 0, dt);
    return gfile_new(e, f);
}

static uint32_t h_freopen(emu *e) {
    FILE *old = xlate(e, A2);
    if (!old) return 0;
    int64_t t0 = io_now_ns();
    FILE *f = freopen(C0, C1, old);
    int64_t dt = io_now_ns() - t0;
    if (!f) { guest_errno_from_host(); gfile_forget(A2); return 0; }
    io_record_open(io_fd_of(f), C0, dt);
    return A2;   // the same stream is reused
}

static uint32_t h_fclose(emu *e) {
    FILE *f = xlate(e, A0);
    if (!f) return (uint32_t)-1;
    int fd = io_fd_of(f);
    int r = fclose(f);
    if (r) guest_errno_from_host();
    io_record_close(fd);
    gfile_forget(A0);
    return (uint32_t)r;
}
static uint32_t h_fflush(emu *e) { FILE *f = xlate(e, A0); return (uint32_t)(f ? fflush(f) : -1); }
static uint32_t h_fread(emu *e) {
    FILE *f = xlate(e, A3);
    if (!f) return 0;
    int64_t t0 = io_now_ns();
    size_t n = fread(P0, A1, A2, f);
    io_record(io_fd_of(f), IO_FREAD, (uint64_t)n * (uint64_t)A1, io_now_ns() - t0);
    if (cfg_nfd_ > 0) config_note_read(io_fd_of(f), A1 * A2, (int)(n * A1), P0);
    return (uint32_t)n;
}
static uint32_t h_fwrite(emu *e) {
    FILE *f = xlate(e, A3);
    if (!f) return 0;
    return (uint32_t)fwrite((const void *)(uintptr_t)A0, A1, A2, f);
}
static uint32_t h_fputc(emu *e) { FILE *f = xlate(e, A1); return (uint32_t)(f ? fputc(I0, f) : -1); }
static uint32_t h_fputs(emu *e) { FILE *f = xlate(e, A1); return (uint32_t)((f && fputs(C0, f) >= 0) ? 0 : -1); }
static uint32_t h_getc(emu *e) { FILE *f = xlate(e, A0); return (uint32_t)(f ? fgetc(f) : -1); }
static uint32_t h_putc(emu *e) { FILE *f = xlate(e, A1); return (uint32_t)(f ? fputc(I0, f) : -1); }
static uint32_t h_ungetc(emu *e) { FILE *f = xlate(e, A1); return (uint32_t)(f ? ungetc(I0, f) : -1); }
static uint32_t h_getwc(emu *e) { FILE *f = xlate(e, A0); return (uint32_t)(f ? fgetwc(f) : 0xffffffffu); }
static uint32_t h_putwc(emu *e) { FILE *f = xlate(e, A1); return (uint32_t)(f ? fputwc((wchar_t)A0, f) : 0xffffffffu); }
static uint32_t h_ungetwc(emu *e) { FILE *f = xlate(e, A1); return (uint32_t)(f ? ungetwc((wint_t)A0, f) : 0xffffffffu); }
static uint32_t h_fseek(emu *e) {
    FILE *f = xlate(e, A0);
    if (!f) return (uint32_t)-1;
    int64_t t0 = io_now_ns();
    int r = fseek(f, (long)(int32_t)A1, I2);
    io_record(io_fd_of(f), IO_LSEEK, 0, io_now_ns() - t0);
    return (uint32_t)r;
}
static uint32_t h_ftell(emu *e) { FILE *f = xlate(e, A0); return (uint32_t)(f ? ftell(f) : -1); }
static uint32_t h_fileno(emu *e) { FILE *f = xlate(e, A0); return (uint32_t)(f ? fileno(f) : -1); }
static uint32_t h_setvbuf(emu *e) {
    FILE *f = xlate(e, A0);
    return (uint32_t)(f ? setvbuf(f, (char *)(uintptr_t)A1, I2, A3) : -1);
}

static uint32_t h_fprintf(emu *e) {
    char buf[2048];
    if (!fmt_ok(C1)) { LOGE("fprintf: format %p is not a guest string", (void *)(uintptr_t)C1); return 0; }
    gva v = { e, 0, 2, 0 };
    // The call that kills the process is the interesting one, so the first few
    // are always logged, not only in trace mode.
    static int logged;
    if (logged < 60) {
        logged++;
        LOGE("sprintf(dst=%#x, fmt=\"%s\") args=%08x %08x %08x %08x", A0,
             C1 ? C1 : "?", A2, A3, A4, A5);
    }
    int n = gvformat(&v, buf, (int)sizeof buf, C1);
    FILE *f = xlate(e, A0);
    if (n < 0) return 0;
    return (uint32_t)fwrite(buf, 1, (size_t)n, f);
}

static uint32_t h_snprintf(emu *e) {
    char stackbuf[4096];
    if (!fmt_ok(C2)) { LOGE("snprintf: format %p is not a guest string", (void *)(uintptr_t)C2); return 0; }
    // dst, size, fmt, then varargs: the first vararg is word 3, not word 2.
    gva v = { e, 0, 3, 0 };
    gva restart = v;
    char *buf = stackbuf;
    char *heap = 0;
    int n = gvformat(&v, stackbuf, (int)sizeof stackbuf, C2);
    // Round 136: a formatted result longer than the stack buffer used to be
    // silently truncated (and the copy below read past the buffer when the
    // guest's size was larger). Format again into a heap buffer sized from the
    // first pass, which reports the full length like vsnprintf.
    if (n >= (int)sizeof stackbuf) {
        heap = (char *)malloc((size_t)n + 1);
        if (heap) {
            v = restart;
            int n2 = gvformat(&v, heap, n + 1, C2);
            if (n2 >= 0) { buf = heap; n = n2; }
        }
    }
    uint32_t sz = A1;
    if (armhost_memwatch && sz > 40)
        LOGE("snprintf(dst=%#x, size=%u, fmt=\"%s\") -> \"%s\"", A0, sz, C2, buf);
    if (sz) {
        int c = n < (int)sz ? n : (int)sz - 1;
        if (c > 0) {
            emu_copylog("snprintf", A0, 0, (uint32_t)c + 1);
            memcpy(P0, buf, (size_t)c);
            ((char *)P0)[c] = 0;
        }
    }
    free(heap);
    return (uint32_t)n;
}

static uint32_t h_sprintf(emu *e) {
    char buf[4096];
    if (!fmt_ok(C1)) { LOGE("sprintf: format %p is not a guest string", (void *)(uintptr_t)C1); return 0; }
    // dst, fmt, then varargs.
    gva v = { e, 0, 2, 0 };
    int n = gvformat(&v, buf, (int)sizeof buf, C1);
    if (armhost_memwatch && guest_str_ok(A0) == 0 && guest_range_ok(A0, 4))
        LOGE("sprintf(dst=%#x, fmt=\"%s\") -> \"%s\"", A0, C1, buf);
    if (n < (int)sizeof buf) {
        emu_copylog("sprintf", A0, 0, (uint32_t)n + 1);
        memcpy(P0, buf, (size_t)n + 1);
    }
    // ISO C and bionic both return the number of characters written, and callers
    // rely on it: `p += sprintf(p, ...)` and `if (sprintf(...) < 0)`. Returning
    // the destination was wrong; the earlier claim that the count "broke
    // callers" was the __aeabi_memset bug fixed later.
    return (uint32_t)n;
}

static uint32_t h_vsnprintf(emu *e) {
    char stackbuf[4096];
    if (!fmt_ok(C2)) { LOGE("vsnprintf: format %p is not a guest string", (void *)(uintptr_t)C2); return 0; }
    gva v = { e, 1, 0, A3 };
    gva restart = v;
    char *buf = stackbuf;
    char *heap = 0;
    int n = gvformat(&v, stackbuf, (int)sizeof stackbuf, C2);
    if (n >= (int)sizeof stackbuf) {
        heap = (char *)malloc((size_t)n + 1);
        if (heap) {
            v = restart;
            int n2 = gvformat(&v, heap, n + 1, C2);
            if (n2 >= 0) { buf = heap; n = n2; }
        }
    }
    uint32_t sz = A1;
    if (armhost_memwatch)
        LOGE("vsnprintf(dst=%#x, size=%u, fmt=\"%s\") -> \"%s\"", A0, sz, C2, buf);
    if (sz) {
        int c = n < (int)sz ? n : (int)sz - 1;
        if (c > 0) {
            emu_copylog("vsnprintf", A0, 0, (uint32_t)c + 1);
            memcpy(P0, buf, (size_t)c);
            ((char *)P0)[c] = 0;
        }
    }
    free(heap);
    return (uint32_t)n;
}

static uint32_t h_vsprintf(emu *e) {
    char buf[4096];
    if (!fmt_ok(C1)) { LOGE("vsprintf: format %p is not a guest string", (void *)(uintptr_t)C1); return A0; }
    gva v = { e, 1, 0, A2 };
    int n = gvformat(&v, buf, (int)sizeof buf, C1);
    if (armhost_memwatch)
        LOGE("vsprintf(dst=%#x, fmt=\"%s\") -> \"%s\"", A0, C1, buf);
    if (n < (int)sizeof buf) {
        emu_copylog("vsprintf", A0, 0, (uint32_t)n + 1);
        memcpy(P0, buf, (size_t)n + 1);
    }
    return A0;   // vsprintf returns the destination too
}

// vasprintf(char **strp, const char *fmt, va_list ap): the result must live in
// guest memory and *strp must be written as a 32-bit word. It was missing from
// the table, so the caller's pointer stayed uninitialised and the next strlen in
// Mono found whatever happened to be there.
static uint32_t h_vasprintf(emu *e) {
    char buf[4096];
    if (!fmt_ok(C1) || !A0 || !guest_range_ok(A0, 4)) return (uint32_t)-1;
    if (A2) {
        gva v = { e, 1, 0, A2 };
        int n = gvformat(&v, buf, (int)sizeof buf, C1);
        if (n < 0) n = 0;
        uint32_t p = emu_alloc(e, (uint32_t)n + 1);
        if (!p) return (uint32_t)-1;
        memcpy((void *)(uintptr_t)p, buf, (size_t)n);
        ((char *)(uintptr_t)p)[n] = 0;
        *(uint32_t *)(uintptr_t)A0 = p;
        return (uint32_t)n;
    }
    return (uint32_t)-1;
}

static uint32_t h_asprintf(emu *e) {
    char buf[4096];
    if (!fmt_ok(C1) || !A0 || !guest_range_ok(A0, 4)) return (uint32_t)-1;
    gva v = { e, 0, 2, 0 };        // strp, fmt, then varargs
    int n = gvformat(&v, buf, (int)sizeof buf, C1);
    if (n < 0) n = 0;
    uint32_t p = emu_alloc(e, (uint32_t)n + 1);
    if (!p) return (uint32_t)-1;
    memcpy((void *)(uintptr_t)p, buf, (size_t)n);
    ((char *)(uintptr_t)p)[n] = 0;
    *(uint32_t *)(uintptr_t)A0 = p;
    return (uint32_t)n;
}

static uint32_t h_sscanf(emu *e) { (void)e; return 0; }

// The guest's own logging. Without this every libunity/libmono message is
// dropped, which hides exactly what a failing engine is trying to say.
// The v-variant takes the same arguments but a va_list instead of the varargs:
// binding it to the print form formatted the *pointer* as the first argument and
// dropped everything else, which is why Mono's and Unity's own error messages
// were never visible in the log.
static uint32_t h_android_log_vprint(emu *e) {
    int prio = I0;
    const char *tag = C1;
    const char *fmt = C2;
    if (!fmt || !A3) return 0;
    char buf[1024];
    gva v = { e, 1, 0, A3 };   // guest va_list in memory
    gvformat(&v, buf, (int)sizeof buf, fmt);
#ifdef __ANDROID__
    __android_log_write(prio, tag ? tag : "guest", buf);
#else
    fprintf(stderr, "[%s] %s\n", tag ? tag : "guest", buf);
#endif
    return (uint32_t)strlen(buf);
}

static uint32_t h_android_log_print(emu *e) {
    int prio = I0;
    const char *tag = C1;
    const char *fmt = C2;
    if (!fmt) return 0;
    char buf[1024];
    gva v = { e, 0, 3, 0 };   // priority, tag, fmt, then varargs
    gvformat(&v, buf, (int)sizeof buf, fmt);
    // Round 141: same priority/tag/text to logcat, and mirrored to the file so
    // the phone run keeps Unity's and Mono's own diagnostics too.
    armhost_log(prio, tag ? tag : "guest", "%s", buf);
    return (uint32_t)strlen(buf);
}

static uint32_t h_android_log_write(emu *e) {
    int prio = I0;
    const char *tag = C1;
    const char *text = C2;
    armhost_log(prio, tag ? tag : "guest", "%s", text ? text : "");
    return text ? (uint32_t)strlen(text) : 0;
}

// ---------------------------------------------------------------------------
// file descriptors
// ---------------------------------------------------------------------------

// A virtual /proc/meminfo. Mono's Boehm GC sizes its heap from the device's
// physical memory and then asks for that much in one mmap reservation - on this
// machine 3.78 GB, which no 32-bit arena can give, so the collector aborted with
// "Bad GET_MEM arg" and the GC thread died. Serving a smaller MemTotal makes it
// reserve a heap the guest can actually have. The content is written into a pipe,
// so ordinary read()/close() work on it unchanged.
static uint32_t serve_meminfo(void) {
    static const char text[] =
        "MemTotal:         524288 kB\n"
        "MemFree:          262144 kB\n"
        "MemAvailable:     262144 kB\n"
        "Buffers:               0 kB\n"
        "Cached:            16384 kB\n"
        "SwapTotal:             0 kB\n"
        "SwapFree:              0 kB\n"
        "Active:                0 kB\n"
        "Inactive:              0 kB\n"
        "Shmem:                 0 kB\n"
        "Slab:                  0 kB\n";
    int fds[2];
    if (pipe(fds) != 0) return (uint32_t)-1;
    ssize_t ignored = write(fds[1], text, sizeof text - 1);
    (void)ignored;
    close(fds[1]);
    return (uint32_t)fds[0];
}

// Mono (and Unity's own asset code) opens files as "<path>/base.apk/assets/...",
// a path the kernel cannot resolve: the bytes live inside the zip. ProxyActivity
// copies assets/bin/Data/Managed out to filesDir, so those opens are redirected
// there. Without this, Mono reads an empty buffer and reports the corlib as an
// "invalid CIL image".
// The descriptor a redirected APK asset was opened on. Mono reports the corlib as
// an "invalid CIL image" while the file on that descriptor is provably correct
// (2,590,208 bytes, "MZ"), so what it reads from it is traced here.
static int g_asset_fd = -1;
// Round 179: which open a read belongs to. fds are REUSED, so a per-fd byte
// total cannot be attributed to a file (round 178 nearly drew a false
// conclusion from exactly that).
static int g_asset_gen = 0;
static int g_asset_gen_of_fd = -1;

static const char *redirect_apk_asset(emu *e, const char *path) {
    static char alt[512];
    if (!path) return 0;
    const char *hit = strstr(path, ".apk/assets/");
    if (!hit || !e->libdir[0]) return 0;
    const char *rest = hit + 5;                    // "assets/..."
    if (strlen(e->libdir) + strlen(rest) + 2 >= sizeof alt) return 0;
    snprintf(alt, sizeof alt, "%s/%s", e->libdir, rest);
    // Round 196: Android's AssetManager exposes a file stored as <name>.split0 ..
    // <name>.splitN as ONE continuous stream, and the engine relies on that: it
    // opens <name>.split0, reads exactly 1 MiB - the real size of that chunk - and
    // then asks for more from the same descriptor (measured, round 194: the last
    // read of generation 2 is `off=1048576, want=19456 -> 0`). We coalesce the
    // chunks into a real <name> at extraction time, so serve that file for the
    // .split0 path too. stat() goes through this same resolver, so the size it
    // reports and the bytes the descriptor yields finally agree.
    {
        size_t alen = strlen(alt);
        if (alen > 7 && !strcmp(alt + alen - 7, ".split0")) {
            static char merged[512];
            snprintf(merged, sizeof merged, "%.*s", (int)(alen - 7), alt);
            if (access(merged, R_OK) == 0) {
                LOGE("split asset: \"%s\" served as the coalesced file", path);
                return merged;
            }
        }
    }
    if (access(alt, R_OK) == 0) {
        LOGE("open(\"%s\") -> \"%s\"", path, alt);
        return alt;
    }
    // Mono probes the assembly both as Managed/<name> and as
    // Managed/mono/2.0/<name>; the extracted tree keeps whatever layout the APK
    // has, so try the other one before giving up.
    const char *slash = strrchr(rest, '/');
    if (slash) {
        const char *base = slash + 1;
        static const char *dirs[] = {
            "assets/bin/Data/Managed/mono/2.0", "assets/bin/Data/Managed", 0
        };
        for (int i = 0; dirs[i]; i++) {
            snprintf(alt, sizeof alt, "%s/%s/%s", e->libdir, dirs[i], base);
            if (access(alt, R_OK) == 0) {
                LOGE("open(\"%s\") -> \"%s\" (fallback)", path, alt);
                return alt;
            }
        }
    }
    return 0;
}

// Which managed assemblies Mono actually opens (distinct paths, in open order).
// The 108,542-method figure is only a fair comparison against what is loaded.
#define ASM_MAX 128
static struct { char path[96]; int reads; } asm_paths_[ASM_MAX];
static int asm_n_;

void host_asm_report(void);

static void note_assembly_open(const char *path) {
    if (!path) return;
    if (!strstr(path, "/Managed/") && !strstr(path, ".dll")) return;
    const char *bn = strrchr(path, '/');
    bn = bn ? bn + 1 : path;
    for (int i = 0; i < asm_n_; i++)
        if (!strcmp(asm_paths_[i].path, bn)) { asm_paths_[i].reads++; return; }
    if (asm_n_ < ASM_MAX) {
        snprintf(asm_paths_[asm_n_].path, sizeof asm_paths_[0].path, "%s", bn);
        asm_paths_[asm_n_].reads = 1;
        asm_n_++;
    }
}


static uint32_t h_open(emu *e) {
    if (C0) note_assembly_open(C0);
    int cfg = config_path(C0);
    int64_t t0 = io_now_ns();
    if (C0) {
        const char *alt = redirect_apk_asset(e, C0);
        if (!alt && strstr(C0, ".apk/assets/")) {
            // A miss is worth knowing about: Mono will report the assembly as an
            // invalid image and exit, with nothing else to go on.
            LOGE("open(\"%s\"): no extracted copy, the guest will see an empty file", C0);
        }
        if (alt) {
            int fd = open(alt, I1, (mode_t)A2);
            if (fd >= 0) {
                // Mono has been reporting the corlib as an "invalid CIL image"
                // even when the path resolves, so the bytes it will actually get
                // are worth printing once per file: a PE/CLI assembly starts with
                // "MZ" (0x4d 0x5a).
                struct stat st;
                unsigned char hdr[8] = {0};
                g_asset_fd = fd; g_asset_gen++; g_asset_gen_of_fd = fd;    // trace this descriptor's reads below
                io_record_open(fd, alt, io_now_ns() - t0);
                if (fstat(fd, &st) == 0 && pread(fd, hdr, 8, 0) == 8)
                    LOGE("opened \"%s\": %lld bytes, magic %02x%02x%02x%02x",
                         alt, (long long)st.st_size, hdr[0], hdr[1], hdr[2], hdr[3]);
                if (cfg) config_open_result(C0, alt, fd, 0);
                return (uint32_t)fd;
            }
            if (cfg) { int e2 = errno; guest_errno_from_host(); config_open_result(C0, alt, fd, e2); }
        }
    }
    if (C0 && !strcmp(C0, "/proc/meminfo")) {
        uint32_t fd = serve_meminfo();
        io_record_open((int)fd, "/proc/meminfo (virtual)", io_now_ns() - t0);
        LOGE("open(\"/proc/meminfo\") -> virtual file (fd %d)", (int)fd);
        return fd;
    }
    int fd = open(C0, I1, (mode_t)A2);
    int64_t dt = io_now_ns() - t0;
    int open_errno = errno;
    if (fd < 0) guest_errno_from_host();
    else io_record_open(fd, C0, dt);
    if (cfg) config_open_result(C0, 0, fd, fd < 0 ? open_errno : 0);
    // Which files the engine opens is the fastest way to see what it is missing.
    if (e->trace) LOGE("open(\"%s\", %#x) -> %d", C0 ? C0 : "?", I1, fd);
    return (uint32_t)fd;
}
static uint32_t h_memmem(emu *e) {
    if (!guest_range_ok(A0, A1) || !guest_range_ok(A2, A3)) return 0;
    return (uint32_t)(uintptr_t)memmem(P0, A1, P2, A3);
}
// The guest's `char **` end pointer is a 32-bit word; write it as one.
static void store_endptr(emu *e, uint32_t where, const char *end) {
    (void)e;
    if (where) *(uint32_t *)(uintptr_t)where = (uint32_t)(uintptr_t)end;
}

static uint32_t h_strtol(emu *e) {
    char *end = 0;
    long v = strtol(C0, &end, I2);
    store_endptr(e, A1, end);
    return (uint32_t)v;
}

// The guest's long is 32 bits and its off64_t is returned in r0:r1.
// lseek64(int fd, off64_t off, int whence) under AAPCS: fd=r0, and the 64-bit
// offset needs an 8-byte aligned register pair, so it is r2:r3 (low=A2,
// high=A3) and `whence` is the first *stack* word (A4). The previous decoding
// (r1:r2 with whence in r3) read a scratch register as the high half, which is
// where the "bogus offset 0x84919A40" of rounds 69-71 came from: the seek the
// guest asked for was legal all along.
// The round-71 "read from offset 0" workaround is gone: a read past EOF must
// return 0, and serving file data instead hid the lseek64 ABI bug for 15 rounds.
// Only the temporary audit logging below remains (round 87).

static uint32_t h_lseek64(emu *e) {
    (void)e;
    int64_t off = (int64_t)(((uint64_t)A3 << 32) | A2);
    int fd = I0, whence = (int)A4;
    if (whence < 0 || whence > 2) {
        LOGE("lseek64(fd %d, off=%lld): bogus whence %d", fd, (long long)off, whence);
        guest_set_errno(EINVAL);
        return (uint32_t)-1;
    }
    int64_t t0 = io_now_ns();
    off_t r = lseek(fd, (off_t)off, whence);
    io_record(fd, IO_LSEEK, 0, io_now_ns() - t0);
    if (r < 0) { guest_errno_from_host(); ret64((uint64_t)(int64_t)-1); return 0; }
    ret64((uint64_t)r);
    return 0;
}

// String helpers whose pointers cross the 32/64-bit boundary unchanged.
static uint32_t h_atoi(emu *e) { (void)e; return (uint32_t)atoi(C0); }
static uint32_t h_atol(emu *e) { (void)e; return (uint32_t)atol(C0); }
static uint32_t h_strcat(emu *e) {
    note_stack_copy("strcat", A0, A1, guest_str_ok(A1) ? (uint32_t)strlen(C1) : 0);
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) { LOGE("strcat(%#x, %#x)", A0, A1); return A0; }
    return (uint32_t)(uintptr_t)strcat((char *)(uintptr_t)A0, C1);
}
static uint32_t h_strncat(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1) ||
        !guest_range_ok(A0, A2 + (uint32_t)strlen(C0) + 1)) {
        LOGE("strncat(%#x, %#x, %u)", A0, A1, A2);
        return A0;
    }
    return (uint32_t)(uintptr_t)strncat((char *)(uintptr_t)A0, C1, A2);
}
static uint32_t h_strrchr(emu *e) {
    if (!guest_str_ok(A0)) return 0;
    return (uint32_t)(uintptr_t)strrchr(C0, I1);
}
static uint32_t h_strtok(emu *e) {
    // A null first argument continues with the buffer of the previous call.
    if (A0 && !guest_str_ok(A0)) return 0;
    if (!guest_str_ok(A1)) return 0;
    return (uint32_t)(uintptr_t)strtok((char *)(uintptr_t)A0, C1);
}
static uint32_t h_strcasecmp(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) return 1;
    return (uint32_t)strcasecmp(C0, C1);
}
static uint32_t h_strncasecmp(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) return 1;
    return (uint32_t)strncasecmp(C0, C1, A2);
}

// ctype(3). libmono imports these, and its managed type-name parser is one of
// the callers: round 136 left the boot dying on
//   Type 'System.Net.Configuration.NetSectionGroup, System, Version=2.0.0.0, ...'
//   not found
// while the type *is* a TypeDef in the game's System.dll (metadata row 732) and
// the assembly is already loaded. The debug log shows Mono asking the loader for
// an assembly literally named " System, Version=2.0.0.0, Culture=neutral, ...":
// the space after the comma was never trimmed because every unimplemented
// import above answered 0. A real device's libc answers isspace(' ') != 0 and
// isalnum('S') != 0, so the assembly name parses to "System" and the same
// Type.GetType() succeeds. These are one line each on purpose.
static uint32_t h_isalnum(emu *e) { (void)e; return (uint32_t)(isalnum(I0) != 0); }
static uint32_t h_isalpha(emu *e) { (void)e; return (uint32_t)(isalpha(I0) != 0); }
static uint32_t h_isspace(emu *e) { (void)e; return (uint32_t)(isspace(I0) != 0); }
static uint32_t h_isdigit(emu *e) { (void)e; return (uint32_t)(isdigit(I0) != 0); }
static uint32_t h_isxdigit(emu *e) { (void)e; return (uint32_t)(isxdigit(I0) != 0); }
static uint32_t h_islower(emu *e) { (void)e; return (uint32_t)(islower(I0) != 0); }
static uint32_t h_isupper(emu *e) { (void)e; return (uint32_t)(isupper(I0) != 0); }
static uint32_t h_isprint(emu *e) { (void)e; return (uint32_t)(isprint(I0) != 0); }
static uint32_t h_isgraph(emu *e) { (void)e; return (uint32_t)(isgraph(I0) != 0); }
static uint32_t h_ispunct(emu *e) { (void)e; return (uint32_t)(ispunct(I0) != 0); }
static uint32_t h_iscntrl(emu *e) { (void)e; return (uint32_t)(iscntrl(I0) != 0); }
static uint32_t h_isblank(emu *e) { (void)e; return (uint32_t)(isblank(I0) != 0); }
static uint32_t h_tolower(emu *e) { (void)e; return (uint32_t)tolower(I0); }
static uint32_t h_toupper(emu *e) { (void)e; return (uint32_t)toupper(I0); }
static uint32_t h_strtoll(emu *e) {
    char *end = 0;
    long long v = strtoll(C0, &end, I2);
    store_endptr(e, A1, end);
    ret64((uint64_t)v);
    return 0;
}
static uint32_t h_strtoull(emu *e) {
    char *end = 0;
    unsigned long long v = strtoull(C0, &end, I2);
    store_endptr(e, A1, end);
    ret64((uint64_t)v);
    return 0;
}

// --- virtual memory -------------------------------------------------------
// Unity's allocator and its asset loader use mmap; without it they get a null
// mapping and corrupt their own bookkeeping. The arena is host memory, so a
// mapping is just an aligned allocation from the guest heap (file contents are
// read in for file-backed mappings).
static uint32_t h_access(emu *e) {
    if (C0 && !strcmp(C0, "/proc/meminfo")) return 0;
    int cfg = config_path(C0);
    int r;
    if (C0) {
        const char *alt = redirect_apk_asset(e, C0);
        if (alt) {
            r = access(alt, I1);
            if (r) guest_errno_from_host();
            if (cfg) {
                cfg_access_++;
                LOGE("config access: \"%s\" mode=%d -> %d errno=%d [at \"%s\"]",
                     C0, I1, r, r ? errno : 0, alt);
            }
            return (uint32_t)r;
        }
    }
    r = access(C0, I1);
    if (r) guest_errno_from_host();
    if (cfg) {
        cfg_access_++;
        LOGE("config access: \"%s\" mode=%d -> %d errno=%d", C0 ? C0 : "(null)", I1, r,
             r ? errno : 0);
    }
    return (uint32_t)r;
}

static uint32_t mmap_common(emu *e, uint32_t addr, uint32_t len, int prot,
                            int flags, int fd, uint64_t off) {
    (void)prot;
    if (!len) return (uint32_t)-1;
    uint32_t rounded = (len + 4095u) & ~4095u;
    // Boehm (Mono's GC) reserves its heap with a *fixed* address and refuses a
    // mapping anywhere else ("Bad GET_MEM arg"), so a hint inside the arena is
    // honoured exactly. The whole arena is mapped, so this only has to make sure
    // the bump allocator will not hand the same range out again.
    if (addr) {
        uint32_t want = (addr + 4095u) & ~4095u;
        uint32_t lo = EMU_HEAP_BASE, hi = EMU_HEAP_BASE + EMU_HEAP_SIZE;
        uint32_t got = 0;
        if (want >= lo && want + rounded <= hi) {
            got = emu_alloc_at(e, want, rounded);
        }
        if (got) {
            if (e->trace) LOGE("mmap(hint=%#x, len=%u) -> %#x (honoured)", addr, len, got);
            return got;
        }
        LOGE("mmap(hint=%#x, len=%u): cannot honour, falling back", addr, len);
    }
    uint32_t p = emu_alloc_aligned(e, 4096, rounded);
    if (!p) {
        LOGE("mmap(addr=%#x, len=%u, prot=%#x, flags=%#x, fd=%d): heap full", addr,
             len, prot, flags, fd);
        emu_stack_chain(e, GCPU->sp, "mmap");
        emu_dump_ring(e, 24);
        return (uint32_t)-1;
    }
    memset((void *)(uintptr_t)p, 0, rounded);
    if (fd >= 0 && !(flags & 0x20 /* MAP_ANONYMOUS */)) {
        uint32_t done = 0;
        while (done < len) {
            ssize_t r = pread(fd, (char *)(uintptr_t)p + done, len - done,
                              (off_t)off + (off_t)done);
            if (r <= 0) break;
            done += (uint32_t)r;
        }
        if (e->trace) LOGE("mmap(len=%u, fd=%d, off=%u) -> %#x (%u bytes read)",
                           len, fd, off, p, done);
    } else if (e->trace) {
        LOGE("mmap(len=%u, anon) -> %#x", len, p);
    }
    return p;
}
// mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off):
// addr/len/prot/flags are r0-r3, fd is stack word 0, and the 64-bit offset sits
// in the next 8-byte aligned slot, i.e. stack words 2 and 3. Binding mmap64 to
// h_mmap read the wrong stack slot for the offset (word 1 is padding for
// mmap64, so the offset was wrong rather than truncated); anon did not care.
static uint32_t h_mmap(emu *e) {
    return mmap_common(e, A0, A1, I2, I3, (int)A4, A5);
}
static uint32_t h_mmap64(emu *e) {
    uint64_t off = (uint64_t)A6 | ((uint64_t)A7 << 32);
    return mmap_common(e, A0, A1, I2, I3, (int)A4, off);
}

static uint32_t h_munmap(emu *e) {
    if (A0) emu_free(e, A0);
    return 0;
}
static uint32_t h_mprotect(emu *e) {
    (void)e;
    if (I2 & 0x4) {         // PROT_EXEC: freshly written code is about to run
        LOGE("mprotect(%#x, %u, %#x): flushing the translation cache", A0, A1, A2);
        emu_flush_tb_and_resume(GCPU->uc, 0, "mprotect");
    }
    return 0;
}

// --- libm ------------------------------------------------------------------
// Doubles are passed in a register pair (softfp), the same as on the host on a
// 64-bit ABI only if they are packed into a single 64-bit value, so they are
// converted explicitly here.
static double d0(void) { return words_to_f64(A0, A1); }
static void putd(double d) {
    uint32_t lo = 0, hi = 0;
    f64_to_words(d, &lo, &hi);
    GCPU->ret = lo;
    GCPU->ret2 = hi;
}
static uint32_t h_atan(emu *e) { (void)e; putd(atan(d0())); return 0; }
static uint32_t h_atanf(emu *e) { (void)e; return f32_to_bits(atanf(bits_to_f32(A0))); }
static uint32_t h_roundf(emu *e) { (void)e; return f32_to_bits(roundf(bits_to_f32(A0))); }
static uint32_t h_truncf(emu *e) { (void)e; return f32_to_bits(truncf(bits_to_f32(A0))); }
static uint32_t h_fmaxf(emu *e) {
    (void)e;
    return f32_to_bits(fmaxf(bits_to_f32(A0), bits_to_f32(A1)));
}
static uint32_t h_fminf(emu *e) {
    (void)e;
    return f32_to_bits(fminf(bits_to_f32(A0), bits_to_f32(A1)));
}
static uint32_t h_rint(emu *e) { (void)e; putd(rint(d0())); return 0; }
static uint32_t h_remainder(emu *e) {
    (void)e;
    putd(remainder(d0(), words_to_f64(A2, A3)));
    return 0;
}
static uint32_t h_ldexp(emu *e) { (void)e; putd(ldexp(d0(), I2)); return 0; }
static uint32_t h_modf(emu *e) {
    (void)e;
    double ip = 0, fp = modf(d0(), &ip);
    if (A2) { uint32_t lo = 0, hi = 0; f64_to_words(ip, &lo, &hi);
              *(uint32_t *)(uintptr_t)A2 = lo; *(uint32_t *)(uintptr_t)(A2 + 4) = hi; }
    putd(fp);
    return 0;
}
static uint32_t h_difftime(emu *e) {
    (void)e;
    putd(difftime((time_t)(int32_t)A0, (time_t)(int32_t)A1));
    return 0;
}

// --- process / system ------------------------------------------------------
// int *__errno(void): the guest reads and writes through the returned pointer.
// Round 128: the pointer is the *calling CPU's* cell, so one thread's EINTR can
// no longer satisfy another thread's `while (fd == -1 && errno == EINTR)`.
static uint32_t h_errno_cell_ptr(emu *e) { (void)e; return guest_errno_cell(); }

static uint32_t h_getpid(emu *e) { (void)e; return (uint32_t)getpid(); }
static uint32_t h_getuid(emu *e) { (void)e; return (uint32_t)getuid(); }
// The guest's `_SC_*` numbers are bionic's, and the host is bionic too, so the
// only correct mapping is a straight forward. Returning made-up values made
// Unity report "Memory = 0mb" (it derives memory from
// sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE)) and gave Mono a runtime that
// believes the device has no memory at all.
static uint32_t h_sysconf(emu *e) {
    (void)e;
    long v = sysconf((int)I0);
    // Mono derives its page size (and from it every allocation size) from a
    // sysconf query, so what it asks for and what it gets back has to be visible:
    // a wrong page size made mono_valloc ask mmap for 3.78 GB.
    static int logged;
    if (logged < 48) {
        logged++;
        LOGE("sysconf(%d) = %ld", (int)I0, v);
    }
    return (v == -1) ? (uint32_t)-1 : (uint32_t)v;
}
static uint32_t h_sleep(emu *e) {
    (void)e;
    struct timespec ts;
    ts.tv_sec = (time_t)A0;
    ts.tv_nsec = 0;
    emu_exec_suspend();
    int r = nanosleep(&ts, 0);
    emu_exec_resume();
    return (uint32_t)r;
}
static uint32_t h_sched_min(emu *e) { (void)e; return 1; }
static uint32_t h_sched_max(emu *e) { (void)e; return 0x7fffffff; }

// --- filesystem ------------------------------------------------------------

static uint32_t h_chmod(emu *e) { (void)e; int r = chmod(C0, (mode_t)A1); if (r) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_mkdir(emu *e) { (void)e; int r = mkdir(C0, (mode_t)A1); if (r) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_unlink(emu *e) { (void)e; int r = unlink(C0); if (r) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_rmdir(emu *e) { (void)e; int r = rmdir(C0); if (r) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_rename(emu *e) { (void)e; int r = rename(C0, C1); if (r) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_truncate(emu *e) { (void)e; int r = truncate(C0, (off_t)(int32_t)A1); if (r) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_utime(emu *e) { (void)e; int r = utime(C0, (const struct utimbuf *)(uintptr_t)A1); if (r) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_statfs(emu *e) {
    // Unity uses this to learn block sizes; the guest layout is not translated,
    // so report failure rather than hand back a mismatched structure.
    (void)e;
    LOGE("statfs(%s) called; returning -1", C0 ? C0 : "?");
    return (uint32_t)-1;
}
static uint32_t h_realpath(emu *e) {
    (void)e;
    char *r = realpath(C0, A1 ? (char *)(uintptr_t)A1 : 0);
    if (!r) return 0;
    return A1 ? A1 : (uint32_t)(uintptr_t)r;
}
static uint32_t h_fcntl(emu *e) { (void)e; int r = fcntl(I0, I1, A2); if (r < 0) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_dup2(emu *e) { (void)e; int r = dup2(I0, I1); if (r < 0) guest_errno_from_host(); return (uint32_t)r; }
static uint32_t h_pipe(emu *e) {
    (void)e;
    int fds[2];
    if (pipe(fds)) { guest_errno_from_host(); return (uint32_t)-1; }
    if (A0) { *(uint32_t *)(uintptr_t)A0 = (uint32_t)fds[0];
              *(uint32_t *)(uintptr_t)(A0 + 4) = (uint32_t)fds[1]; }
    return 0;
}

// opendir/readdir/closedir: the guest's struct dirent is a different layout from
// the host's, so the few fields it reads (d_name, d_type) are copied out.
//
// Round 143: both pointers this used to hand out were 64-bit *host* pointers cut
// to 32 bits (`return (uint32_t)(uintptr_t)d`, and a `static uint8_t buf[]` for the
// dirent). On a 64-bit host the guest then passes a wild address back, and the
// host dereferences it:
//
//     [armhost] host crash: signal 11 at 0x50215128 (guest cpu 34)
//     [armhost]   hist readdir(0x50215110, 0, 0x1, 0x10)
//
// (0x50215128 is 0x750250215128 truncated, i.e. the DIR* of opendir). No guest
// code ever called opendir before the frame loop started running in round 143, so
// the truncation had never been reached. DIR now gets a handle from a table, and
// the dirent is built in the guest heap like every other structure the guest
// reads.
#define GUEST_DIRENT_SIZE 264
#define GD_MAX 32
// Below EMU_ARENA_BASE (0x80000000), so a handle can never be mistaken for a
// guest pointer.
#define GD_BASE 0x5d000000u
static struct { uint32_t guest; DIR *host; } g_dirs[GD_MAX];
static pthread_mutex_t g_dir_lock_ = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_dirent_guest;

static DIR *dir_from_guest(uint32_t h) {
    DIR *out = 0;
    if (h < GD_BASE) return 0;
    uint32_t i = (h - GD_BASE) / 4u;
    if (i >= GD_MAX || (h - GD_BASE) % 4u) return 0;
    pthread_mutex_lock(&g_dir_lock_);
    if (g_dirs[i].guest == h) out = g_dirs[i].host;
    pthread_mutex_unlock(&g_dir_lock_);
    return out;
}

static uint32_t h_opendir(emu *e) {
    (void)e;
    DIR *d = opendir(C0);
    if (!d) { guest_errno_from_host(); return 0; }
    uint32_t h = 0;
    pthread_mutex_lock(&g_dir_lock_);
    for (uint32_t i = 0; i < GD_MAX; i++)
        if (!g_dirs[i].host) {
            g_dirs[i].host = d;
            g_dirs[i].guest = GD_BASE + i * 4u;
            h = g_dirs[i].guest;
            break;
        }
    pthread_mutex_unlock(&g_dir_lock_);
    if (!h) {
        closedir(d);
        LOGE("opendir(%s): all %d DIR handles are in use", C0, GD_MAX);
        return 0;
    }
    pthread_mutex_lock(&g_io_lock);
    g_io_opendir++;
    pthread_mutex_unlock(&g_io_lock);
    return h;
}
static uint32_t h_closedir(emu *e) {
    (void)e;
    DIR *d = dir_from_guest(A0);
    if (!d) return 0;
    pthread_mutex_lock(&g_dir_lock_);
    for (uint32_t i = 0; i < GD_MAX; i++)
        if (g_dirs[i].host == d) { g_dirs[i].host = 0; g_dirs[i].guest = 0; break; }
    pthread_mutex_unlock(&g_dir_lock_);
    return (uint32_t)closedir(d);
}
static uint32_t h_readdir(emu *e) {
    DIR *d = dir_from_guest(A0);
    if (!d) {
        LOGE("readdir(%#x): not a DIR handle we handed out", A0);
        return 0;
    }
    struct dirent *de = readdir(d);
    pthread_mutex_lock(&g_io_lock);
    g_io_readdir++;
    pthread_mutex_unlock(&g_io_lock);
    if (!de) return 0;
    if (!g_dirent_guest) g_dirent_guest = emu_alloc(e, GUEST_DIRENT_SIZE);
    if (!g_dirent_guest) return 0;
    uint8_t *buf = (uint8_t *)(uintptr_t)g_dirent_guest;
    memset(buf, 0, GUEST_DIRENT_SIZE);
    // bionic arm: d_ino(8) d_off(8) d_reclen(2) d_type(1) d_name[]
    uint64_t ino = (uint64_t)de->d_ino;
    memcpy(buf + 0, &ino, 8);
    *(uint16_t *)(buf + 16) = (uint16_t)(GUEST_DIRENT_SIZE);
    buf[18] = (uint8_t)de->d_type;
    snprintf((char *)buf + 19, GUEST_DIRENT_SIZE - 19, "%s", de->d_name);
    return g_dirent_guest;    // shared buffer, like the host one
}

// --- stdio -----------------------------------------------------------------
static uint32_t h_puts(emu *e) { (void)e; return (uint32_t)puts(C0); }
static uint32_t h_putchar(emu *e) { (void)e; return (uint32_t)putchar(I0); }
static uint32_t h_clearerr(emu *e) { (void)e; if (A0) clearerr((FILE *)(uintptr_t)A0); return 0; }
static uint32_t h_fgets(emu *e) {
    (void)e;
    return (uint32_t)(uintptr_t)fgets((char *)(uintptr_t)A0, I1, (FILE *)(uintptr_t)A2);
}
// printf/vprintf go through the guest's FILE table; the formatted text is what
// matters, and the guest's stdout normally is the log.
static uint32_t h_perror(emu *e) {
    (void)e;
    perror(C0);
    return 0;
}

// --- signals / threads the guest asks for but does not need ----------------
static uint32_t h_ret0(emu *e) { (void)e; return 0; }

// --- the last few imports Mono needs, implemented instead of stubbed ---------

// printf(fmt, ...) and vfprintf(fp, fmt, ap). The guest's stdout is a log stream
// here, and what matters is that the text is actually produced: Mono reports its
// fatal errors through vprintf, which was a no-op, so the reason for `exit(1)`
// was invisible.
static uint32_t h_printf(emu *e) {
    char buf[2048];
    if (!fmt_ok(C0)) return (uint32_t)-1;
    gva v = { e, 0, 1, 0 };
    int n = gvformat(&v, buf, (int)sizeof buf, C0);
    if (n < 0) return (uint32_t)-1;
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_ERROR, "guest", buf);
#else
    fputs(buf, stderr);
#endif
    return (uint32_t)n;
}

static uint32_t h_vfprintf(emu *e) {
    char buf[2048];
    if (!fmt_ok(C1) || !A2) return (uint32_t)-1;
    gva v = { e, 1, 0, A2 };
    int n = gvformat(&v, buf, (int)sizeof buf, C1);
    if (n < 0) return (uint32_t)-1;
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_ERROR, "guest", buf);
#else
    fputs(buf, stderr);
#endif
    (void)A0;
    return (uint32_t)n;
}

static uint32_t h_vprintf(emu *e) {
    char buf[2048];
    if (!fmt_ok(C0) || !A1) return (uint32_t)-1;
    gva v = { e, 1, 0, A1 };
    int n = gvformat(&v, buf, (int)sizeof buf, C0);
    if (n < 0) return (uint32_t)-1;
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_ERROR, "guest", buf);
#else
    fputs(buf, stderr);
#endif
    return (uint32_t)n;
}

// strlcpy(dst, src, size): bionic's bounded copy, returning strlen(src).
// setenv/unsetenv/putenv: Unity uses them to turn engine features off once it has
// decided the platform cannot provide them, so a missing unsetenv keeps options
// enabled that the engine has already given up on.
static uint32_t h_setenv(emu *e) {
    if (!guest_str_ok(A0)) return (uint32_t)-1;
    const char *val = (A2 && guest_str_ok(A2)) ? C2 : "";
    return (uint32_t)setenv(C0, val, (int)A3);
}
static uint32_t h_unsetenv(emu *e) {
    if (!guest_str_ok(A0)) return (uint32_t)-1;
    return (uint32_t)unsetenv(C0);
}
static uint32_t h_putenv(emu *e) {
    if (!guest_str_ok(A0)) return (uint32_t)-1;
    return (uint32_t)putenv((char *)(uintptr_t)A0);
}

static uint32_t h_strlcpy(emu *e) {
    if (!guest_range_ok(A0, A2) || !guest_str_ok(A1)) return 0;
    size_t n = strlen(C1);
    if (A2) {
        size_t c = (n < A2 - 1) ? n : A2 - 1;
        emu_copylog("strlcpy", A0, A1, (uint32_t)c + 1);
        memcpy((void *)(uintptr_t)A0, C1, c);
        ((char *)(uintptr_t)A0)[c] = 0;
    }
    return (uint32_t)n;
}

static uint32_t h_getdtablesize(emu *e) { (void)e; return 1024; }

// bsearch(key, base, nmemb, size, cmp): the comparator is guest code, so each
// comparison is run through emu_call_on_temp_cpu - a host bsearch() cannot call
// an ARM function.
// Round 95: this used to be bound to h_ret0 (always NULL) because the
// guest-comparator path once ran with sp=0xfffffff8 and killed the run; round 76
// traced that symptom to a cross-thread resume race and fixed it. The stub is
// the prime suspect for the bare type-load error (a typedef lookup returning 0),
// so the real implementation is bound and counted.
// Round 96: the counters are split (entered / early return / comparator calls /
// comparator sign) and the arguments of the first 3 calls are logged, so "0
// non-zero" cannot be produced by the argument guard alone (review 095).
// Round 97: the two search-direction branches were inverted (review 095-r2);
// they are swapped and the round 96 counters are kept so the effect is visible.
static uint64_t bs_entered_, bs_early_, bs_cmp_, bs_neg_, bs_zero_, bs_pos_;
static int bs_timed_;
void hostlibc_bsearch_stats(uint64_t *v) {
    if (!v) return;
    v[0] = bs_entered_;
    v[1] = bs_early_;
    v[2] = bs_cmp_;
    v[3] = bs_neg_;
    v[4] = bs_zero_;
    v[5] = bs_pos_;
}
static uint32_t h_bsearch(emu *e) {
    uint32_t key = A0, base = A1, n = A2, size = A3;
    uint32_t cmp = A4;
    uint64_t span = (uint64_t)n * size;
    int range_ok = span <= 0xffffffffu && guest_range_ok(base, (uint32_t)span);
    bs_entered_++;
    if (bs_entered_ <= 3)
        LOGE("bsearch #%llu: key=%#x base=%#x n=%u size=%u span=%llu cmp=%#x "
             "range_ok=%d",
             (unsigned long long)bs_entered_, key, base, n, size,
             (unsigned long long)span, cmp, range_ok);
    if (!size || !n || !cmp || !range_ok) {
        bs_early_++;
        if (bs_early_ <= 3)
            LOGE("bsearch early #%llu: size=%u n=%u cmp=%#x span=%llu range_ok=%d",
                 (unsigned long long)bs_early_, size, n, cmp,
                 (unsigned long long)span, range_ok);
        return 0;
    }
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint32_t a[2] = { key, base + mid * size };
        struct timespec t0, t1;
        if (!bs_timed_) clock_gettime(CLOCK_MONOTONIC, &t0);
        bs_cmp_++;
        int r = (int)emu_call_on_temp_cpu(e, cmp, a, 2);
        if (!bs_timed_) {
            clock_gettime(CLOCK_MONOTONIC, &t1);
            long us = (long)((t1.tv_sec - t0.tv_sec) * 1000000 +
                             (t1.tv_nsec - t0.tv_nsec) / 1000);
            bs_timed_ = 1;
            LOGE("bsearch comparator: first call took %ld us (r=%d)", us, r);
        }
        if (r < 0) bs_neg_++;
        else if (r > 0) bs_pos_++;
        else { bs_zero_++; return base + mid * size; }
        // Round 97: these two branches were inverted. cmp(key, element) < 0 means
        // the key sorts before the element, so the match is mid or to its left
        // (hi = mid); r > 0 means it is to the right (lo = mid + 1). The old code
        // moved away from the match and only found it when a midpoint landed on it.
        if (r < 0) hi = mid;
        else lo = mid + 1;
    }
    return 0;
}

static uint32_t h_readlink(emu *e) {
    if (!guest_str_ok(A0) || !guest_range_ok(A1, A2)) return (uint32_t)-1;
    ssize_t n = readlink(C0, (char *)(uintptr_t)A1, (size_t)A2);
    if (n < 0) return (uint32_t)-1;
    if ((uint32_t)n < A2) ((char *)(uintptr_t)A1)[n] = 0;
    return (uint32_t)n;
}

static uint32_t h_getcwd(emu *e) {
    if (!guest_range_ok(A0, A1)) return 0;
    char *r = getcwd((char *)(uintptr_t)A0, (size_t)A1);
    return r ? A0 : 0;
}

// Mono asks for the bounds of the current thread's stack (for its GC scan and for
// overflow checks). The values only have to be a plausible guest range: the
// thread's own stack is inside the arena.
static uint32_t h_pthread_getattr_np(emu *e) { (void)e; return 0; }
static uint32_t h_pthread_attr_getstack(emu *e) {
    (void)e;
    // The real range of the calling CPU's stack. Reporting `sp - 2 MiB .. sp`
    // made the range end exactly at sp, so a live local (at or above sp) could
    // never satisfy Mono's bounds check and every thread failed the
    // threads.c:928 assertion.
    uint32_t lo = 0, hi = 0;
    if (!emu_stack_bounds(GCPU, &lo, &hi)) {
        lo = EMU_STACK_TOP - EMU_THREAD_SIZE;
        hi = EMU_STACK_TOP;
    }
    if (A1 && guest_range_ok(A1, 4)) {
        emu_copylog("pthread_attr_getstack.lo", A1, 0, 4);
        *(uint32_t *)(uintptr_t)A1 = lo;
    }
    if (A2 && guest_range_ok(A2, 4)) {
        emu_copylog("pthread_attr_getstack.hi", A2, 0, 4);
        *(uint32_t *)(uintptr_t)A2 = hi - lo;
    }
    return 0;
}

// --- guest signal table -----------------------------------------------------
// Mono's Boehm GC stops the world by *signalling* the other guest threads
// (SIGPWR to suspend, SIGXCPU to resume), and Mono turns a null-pointer access
// into a managed NullReferenceException from its SIGSEGV handler. Both need the
// guest's handlers to be recorded and actually run, which nothing did before:
// sigaction/signal were no-ops and kill/pthread_kill returned -1, so a
// collection could never finish (every thread parked in GC_end_blocking).
//
// Round 151: this used to be a pure recorder, and it zeroed *20 bytes* of the
// caller's oldact. bionic's arm32 struct sigaction is 16 bytes
// {sa_handler, sa_mask, sa_flags, sa_restorer} (kernel layout, because 32-bit
// bionic uses <linux/signal.h> as-is). Mono's add_signal_handler (libmono
// 0x1292dc) keeps `struct sigaction previous_sa` at fp-48 and the
// `struct sigaction sa` it is installing at fp-32 - exactly 16 bytes apart - so
// the 4-byte overrun overwrote sa_handler *before* mono_sigaction (0x2c3e48)
// read it back at 0x2c3ed8 and stored it in its dispatch table (0x39fa9c). That
// is the whole round-150 puzzle: mono_signal_handlers[SIGSEGV] was 0 because our
// shim destroyed the caller's struct, not because Mono passed NULL. The table now
// stores the real action, writes a real 16-byte previous action back, and every
// call is logged with its caller so a lost handler can never hide again.
#define GSIG_MAX 65
#define GSIG_SA_SIGINFO 0x00000004u
#define GSIG_SA_ONSTACK 0x08000000u
#define GSIG_SA_RESTART 0x10000000u

typedef struct {
    uint32_t handler, mask, flags, restorer;
    int set;
} guest_sigaction;
static guest_sigaction g_sig[GSIG_MAX];
static uint64_t g_sig_calls_;

int host_sig_handler(int sig, uint32_t *handler, uint32_t *flags) {
    if (sig <= 0 || sig >= GSIG_MAX || !g_sig[sig].set) return 0;
    if (handler) *handler = g_sig[sig].handler;
    if (flags) *flags = g_sig[sig].flags;
    return 1;
}

// Round 151: the last 64 sigaction calls, so a handler that arrives as 0 can be
// traced to the caller that passed it (or to the shim that broke it).
#define SIGACTION_RING 64
typedef struct {
    int sig;
    uint32_t handler, mask, flags, restorer;   // the action the caller passed
    uint32_t old_handler, old_flags;           // what we returned in oldact
    uint32_t act, oldact, ret;
    uint32_t lr;                               // our return into libmono's wrapper
    uint32_t site;                             // the wrapper's caller's return addr
    uint32_t caller_act;                       // wrapper's saved caller struct ptr
    uint32_t caller_handler;                   // handler the caller asked for
    uint32_t caller_words[4];
    int is_wrapper, caller_ok;
    const char *site_name;
} sigaction_rec;
static sigaction_rec g_sar[SIGACTION_RING];
static int g_sar_n;
static int g_sar_dumped;

static uint32_t gsig_read_u32(uint32_t a) {
    uint32_t v = 0;
    if (guest_range_ok(a, 4)) memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}

// The one caller that installs Mono's SIGSEGV handler, named from the
// disassembly of this libmono build (0x1292dc is add_signal_handler; the six
// installs return to 0x12937c).
static const char *gsig_caller_name(emu *e, uint32_t site) {
    uint32_t base = module_base_of(e, "libmono.so");
    if (!base || !site) return "?";
    switch (site - base) {
    case 0x12937c: return "add_signal_handler";
    case 0x129478:
    case 0x12948c: return "remove_signal_handler";
    case 0x2c3bf8: return "GC_install_signals(SIGPWR)";
    case 0x2c3c34: return "GC_install_signals(SIGXCPU)";
    default: return "?";
    }
}

static uint32_t h_sigaction(emu *e) {
    int sig = (int)I0;
    uint32_t act = A1, oldact = A2;
    uint32_t lr = GCPU ? GCPU->lr : 0;
    uint32_t sp = GCPU ? GCPU->sp : 0;
    uint32_t nw[4] = {0, 0, 0, 0}, ov[4];
    int nw_ok = 0, ov_ok = 0;
    if (sig <= 0 || sig >= GSIG_MAX) {
        guest_set_errno(EINVAL);
        LOGE("sigaction(%d): EINVAL (signal out of range)", sig);
        return (uint32_t)-1;
    }
    if (act) {
        if (!guest_range_ok(act, 16)) {
            guest_set_errno(EFAULT);
            LOGE("sigaction(%d): EFAULT (act=%#x outside the arena)", sig, act);
            return (uint32_t)-1;
        }
        memcpy(nw, (const void *)(uintptr_t)act, 16);
        nw_ok = 1;
    }
    if (g_sig[sig].set) {
        ov[0] = g_sig[sig].handler;
        ov[1] = g_sig[sig].mask;
        ov[2] = g_sig[sig].flags;
        ov[3] = g_sig[sig].restorer;
    } else {
        memset(ov, 0, sizeof ov);
    }
    // POSIX order: the previous action is written back before the new one is
    // installed. Exactly 16 bytes - never a word more (see the round-151 note).
    if (oldact) {
        if (!guest_range_ok(oldact, 16)) {
            guest_set_errno(EFAULT);
            LOGE("sigaction(%d): EFAULT (oldact=%#x outside the arena)", sig, oldact);
            return (uint32_t)-1;
        }
        memcpy((void *)(uintptr_t)oldact, ov, 16);
        ov_ok = 1;
    }
    if (nw_ok) {
        g_sig[sig].handler = nw[0];
        g_sig[sig].mask = nw[1];
        g_sig[sig].flags = nw[2];
        g_sig[sig].restorer = nw[3];
        g_sig[sig].set = 1;
    }
    // Mono installs all of its handlers through libmono's own chaining wrapper
    // at 0x2c3e48: the wrapper copies the caller's struct, replaces sa_handler
    // with its dispatcher (0x2c3f14), calls the real sigaction (us), then stores
    // the caller's handler in mono_signal_handlers[signo]. When our entry's lr
    // is that wrapper's return address, the caller's struct pointer is at
    // [sp+0x10] and the wrapper's own caller's return address at [sp+0x3c].
    uint32_t site = 0, caller_act = 0;
    int is_wrapper = 0;
    uint32_t mono_base = module_base_of(e, "libmono.so");
    if (mono_base && (lr & ~1u) == mono_base + 0x2c3eae) {
        is_wrapper = 1;
        // The wrapper stores its caller's struct pointer at [sp+0x10] only when
        // the caller passed a non-NULL act; on a query it leaves that slot as
        // whatever the caller's stack held, so it is only read for an install.
        // The struct itself lives in the caller's frame just above our sp.
        if (act) {
            caller_act = gsig_read_u32(sp + 0x10);
            if (caller_act <= sp || caller_act >= sp + 0x400)
                caller_act = 0;
        }
        site = gsig_read_u32(sp + 0x3c);
    }
    uint32_t cw[4] = {0, 0, 0, 0};
    int caller_ok = 0;
    if (is_wrapper && caller_act && guest_range_ok(caller_act, 16)) {
        memcpy(cw, (const void *)(uintptr_t)caller_act, 16);
        caller_ok = 1;
    }
    g_sig_calls_++;
    {
        char b1[112], b2[112];
        const char *site_name = is_wrapper ? gsig_caller_name(e, site) : "?";
        LOGE("sigaction(%d): act=%#x handler=%#x mask=%#x flags=%#x%s%s "
             "restorer=%#x result=0%s | oldact=%#x -> old handler=%#x flags=%#x%s | "
             "lr=%#x [%s]%s",
             sig, act, nw_ok ? nw[0] : 0, nw_ok ? nw[1] : 0,
             nw_ok ? nw[2] : 0,
             (nw_ok && (nw[2] & GSIG_SA_SIGINFO)) ? " SA_SIGINFO" : "",
             (nw_ok && (nw[2] & GSIG_SA_ONSTACK)) ? " SA_ONSTACK" : "",
             nw_ok ? nw[3] : 0, nw_ok ? "" : " (query)", oldact,
             ov[0], ov[2], ov_ok ? "" : " (no oldact)", lr,
             describe_addr(e, lr, b1, sizeof b1),
             is_wrapper ? " (libmono chaining wrapper)" : "");
        if (is_wrapper) {
            LOGE("sigaction(%d): wrapper caller=%#x [%s] %s | saved act=%#x "
                 "caller words=%08x %08x %08x %08x -> caller handler=%#x",
                 sig, site, describe_addr(e, site, b2, sizeof b2), site_name,
                 caller_act, cw[0], cw[1], cw[2], cw[3], caller_ok ? cw[0] : 0);
        }
    }
    {
        sigaction_rec *r = &g_sar[g_sar_n % SIGACTION_RING];
        memset(r, 0, sizeof *r);
        r->sig = sig;
        r->handler = nw_ok ? nw[0] : 0;
        r->mask = nw_ok ? nw[1] : 0;
        r->flags = nw_ok ? nw[2] : 0;
        r->restorer = nw_ok ? nw[3] : 0;
        r->old_handler = ov[0];
        r->old_flags = ov[2];
        r->act = act;
        r->oldact = oldact;
        r->ret = 0;
        r->lr = lr;
        r->site = site;
        r->caller_act = caller_act;
        r->caller_handler = caller_ok ? cw[0] : 0;
        memcpy(r->caller_words, cw, sizeof cw);
        r->is_wrapper = is_wrapper;
        r->caller_ok = caller_ok;
        r->site_name = is_wrapper ? gsig_caller_name(e, site) : "?";
        g_sar_n++;
    }
    return 0;
}

static uint32_t h_signal(emu *e) {
    int sig = (int)I0;
    uint32_t old = 0;
    if (sig <= 0 || sig >= GSIG_MAX) {
        guest_set_errno(EINVAL);
        return (uint32_t)-1;
    }
    if (g_sig[sig].set) old = g_sig[sig].handler;
    g_sig[sig].handler = A1;
    g_sig[sig].mask = 0;
    g_sig[sig].flags = GSIG_SA_RESTART;   // bionic's signal() == bsd_signal()
    g_sig[sig].restorer = 0;
    g_sig[sig].set = 1;
    {
        char b[112];
        LOGE("signal(%d, %#x): old=%#x from %s", sig, A1, old,
             describe_addr(e, GCPU ? GCPU->lr : 0, b, sizeof b));
    }
    return old;
}

// bionic arm32 sigset_t is one 32-bit word, bit (signo - 1); signals 33..64 have
// no bit in it. These used to be no-ops, so every sa_mask and every sigprocmask
// set a guest built stayed uninitialised stack garbage.
static uint32_t h_sigemptyset(emu *e) {
    (void)e;
    if (!A0 || !guest_range_ok(A0, 4)) { guest_set_errno(EFAULT); return (uint32_t)-1; }
    *(uint32_t *)(uintptr_t)A0 = 0;
    return 0;
}
static uint32_t h_sigfillset(emu *e) {
    (void)e;
    if (!A0 || !guest_range_ok(A0, 4)) { guest_set_errno(EFAULT); return (uint32_t)-1; }
    *(uint32_t *)(uintptr_t)A0 = 0xffffffffu;
    return 0;
}
static uint32_t h_sigaddset(emu *e) {
    (void)e;
    int sig = (int)I1;              // bionic: sigaddset(set, signo)
    if (sig < 1 || sig >= GSIG_MAX) { guest_set_errno(EINVAL); return (uint32_t)-1; }
    if (!A0 || !guest_range_ok(A0, 4)) { guest_set_errno(EFAULT); return (uint32_t)-1; }
    if (sig <= 32) *(uint32_t *)(uintptr_t)A0 |= 1u << (sig - 1);
    return 0;
}
static uint32_t h_sigdelset(emu *e) {
    (void)e;
    int sig = (int)I1;
    if (sig < 1 || sig >= GSIG_MAX) { guest_set_errno(EINVAL); return (uint32_t)-1; }
    if (!A0 || !guest_range_ok(A0, 4)) { guest_set_errno(EFAULT); return (uint32_t)-1; }
    if (sig <= 32) *(uint32_t *)(uintptr_t)A0 &= ~(1u << (sig - 1));
    return 0;
}
static uint32_t h_sigismember(emu *e) {
    (void)e;
    int sig = (int)I1;
    if (sig < 1 || sig >= GSIG_MAX) { guest_set_errno(EINVAL); return (uint32_t)-1; }
    if (!A0 || !guest_range_ok(A0, 4)) { guest_set_errno(EFAULT); return (uint32_t)-1; }
    if (sig > 32) return 0;
    return (*(uint32_t *)(uintptr_t)A0 >> (sig - 1)) & 1u;
}
// Round 151: sigprocmask changes the calling thread's mask (the same per-CPU
// word sigsuspend already uses). It was h_ret0 before, so a guest that blocked a
// signal still had it delivered.
static uint32_t h_sigprocmask(emu *e) {
    emu_cpu *c = GCPU;
    int how = (int)I0;
    uint32_t set = A1, oldset = A2;
    if (!c) return (uint32_t)-1;
    uint32_t cur = c->sig_mask, nw = 0;
    if (how != 0 && how != 1 && how != 2) { guest_set_errno(EINVAL); return (uint32_t)-1; }
    if (oldset) {
        if (!guest_range_ok(oldset, 4)) { guest_set_errno(EFAULT); return (uint32_t)-1; }
        memcpy((void *)(uintptr_t)oldset, &cur, 4);
    }
    if (set) {
        if (!guest_range_ok(set, 4)) { guest_set_errno(EFAULT); return (uint32_t)-1; }
        memcpy(&nw, (const void *)(uintptr_t)set, 4);
        switch (how) {
        case 0: cur |= nw; break;        // SIG_BLOCK
        case 1: cur &= ~nw; break;       // SIG_UNBLOCK
        case 2: cur = nw; break;         // SIG_SETMASK
        }
        c->sig_mask = cur;
    }
    {
        char b[112];
        LOGE("sigprocmask(how=%d, set=%#x, oldset=%#x): mask %#x -> %#x from %s",
             how, set ? gsig_read_u32(set) : 0, oldset, c->sig_mask, cur,
             describe_addr(e, GCPU->lr, b, sizeof b));
    }
    return 0;
}

void hostlibc_sigaction_dump(void) {
    if (!g_sig_calls_ && !g_sar_n) return;
    LOGE("sigaction: calls=%llu installed: 3=%#x 4=%#x 6=%#x 7=%#x 8=%#x 11=%#x "
         "24=%#x 30=%#x | ring=%d/%d",
         (unsigned long long)g_sig_calls_,
         g_sig[3].handler, g_sig[4].handler, g_sig[6].handler, g_sig[7].handler,
         g_sig[8].handler, g_sig[11].handler, g_sig[24].handler,
         g_sig[30].handler, g_sar_n < SIGACTION_RING ? g_sar_n : SIGACTION_RING,
         SIGACTION_RING);
    if (g_sar_dumped >= g_sar_n) return;
    int first = g_sar_dumped;
    if (g_sar_n - first > SIGACTION_RING) first = g_sar_n - SIGACTION_RING;
    for (int k = first; k < g_sar_n; k++) {
        const sigaction_rec *r = &g_sar[k % SIGACTION_RING];
        LOGE("sigaction[%d] sig=%d handler=%#x mask=%#x flags=%#x old=%#x/%#x "
             "act=%#x oldact=%#x | lr=%#x caller=%#x %s | saved_act=%#x "
             "caller_handler=%#x words=%08x %08x %08x %08x",
             k + 1, r->sig, r->handler, r->mask, r->flags, r->old_handler,
             r->old_flags, r->act, r->oldact, r->lr, r->site, r->site_name,
             r->caller_act, r->caller_handler, r->caller_words[0],
             r->caller_words[1], r->caller_words[2], r->caller_words[3]);
    }
    g_sar_dumped = g_sar_n;
}

// Mark the signal pending on the target guest thread; it is delivered at that
// thread's next block boundary (see hook_signal in emu.c).
extern int host_sig_pending(uint32_t thread_id, int sig);

// Round 151: OpenSL ES is not implemented in this runtime, and the generic
// "unknown import" thunk used to answer 0 (= SL_RESULT_SUCCESS) without writing
// slCreateEngine's out-parameter. CRI (libcri_ware_unity.so+0x81418) checks only
// for a non-zero result and treats 0 as "engine created", then calls
// (*engineObject)->Realize and faults on the still-NULL engine object:
//
//   81418: bl slCreateEngine@plt
//   8141c: cmp r0, #0
//   81420: beq 814c0        ; "success" -> ldr r1,[r0=engineObject] -> NULL
//
// (The non-zero branch also falls through to 0x814c0 after its cleanup, so a
// plain "unsupported" answer still faults: the caller unconditionally derefs the
// engine.) What CRI needs is a live object model, not audio: a fake engine whose
// vtable's Realize/GetInterface/CreateOutputMix/CreateAudioPlayer answer success
// and hand out further fake objects. Every method is a guest thunk, so the call
// comes back into this file; nothing ever reaches real OpenSL ES.
#define SL_FAKE_BASE   (EMU_DATA_BASE + 0x00080000u)
#define SL_VTABLE_OBJECT (SL_FAKE_BASE + 0x200u)   // SLObjectItf_
#define SL_VTABLE_ENGINE (SL_FAKE_BASE + 0x2C0u)   // SLEngineItf_
#define SL_VTABLE_NOOP   (SL_FAKE_BASE + 0x380u)   // play / bufferqueue / volume
#define SL_VTABLE_PLAY   (SL_FAKE_BASE + 0x400u)   // round 246: real buffer queue
#define SL_OBJ_ENGINE  (SL_FAKE_BASE + 0x00u)
#define SL_OBJ_MIX     (SL_FAKE_BASE + 0x20u)
#define SL_OBJ_PLAYER  (SL_FAKE_BASE + 0x40u)
#define SL_OBJ_ENGINE_ITF (SL_FAKE_BASE + 0x60u)
#define SL_OBJ_MIX_ITF    (SL_FAKE_BASE + 0x80u)
#define SL_OBJ_PLAY_ITF   (SL_FAKE_BASE + 0xA0u)
#define SL_VTABLE_SLOTS 32
#define SL_TYPE_ENGINE 1u
#define SL_TYPE_MIX    2u
#define SL_TYPE_PLAYER 3u
#define SL_TYPE_IFACE  4u
static int sl_ready;

// Round 246: the buffer-queue sink. The object model above is still fake, but the
// player now owns a real AudioTrack: SLDataFormat_PCM is parsed out of the caller's
// SLDataSource, the track is created through the JNI bridge, Enqueue writes the
// guest PCM into it and then calls the guest callback so CRI refills the queue.
typedef struct {
    jobject track;       // global ref to android.media.AudioTrack
    jmethodID write_m;   // write(byte[], int, int) -> int
    jmethodID play_m, pause_m;     // round 249: SetPlayState is honoured
    jmethodID head_m;              // getPlaybackHeadPosition() -> int (frames)
    jmethodID vol_m;               // setVolume(float), only if the volume path is hit
    int rate, channels, bits, buffers;
    int created;
    int enqueues;
    long total_bytes;
    int cb_calls, cb_depth, cb_slot;
    uint32_t cb_fn, cb_ctx;
    // round 249: playback state, GetState pacing and the cheap content check
    int play_state;        // last SLPlayState seen (1 stopped, 2 paused, 3 playing)
    int paused;            // 1 while the AudioTrack is paused
    int state_logged;      // transitions logged
    int getst_calls;
    long stat_nonzero, stat_samples, stat_peak;   // accumulated content statistics
    int stat_buffers;
    // round 250: the first 100 buffers are counted separately, so a short non-silent
    // burst cannot hide inside the aggregate; the first few are also dumped.
    long stat100_nonzero, stat100_bytes, stat100_peak;
} sl_sink_t;
static sl_sink_t sl_sink;

static int sl_write_out(uint32_t out, uint32_t value) {
    if (!out || !guest_range_ok(out, 4)) return 0;
    memcpy((void *)(uintptr_t)out, &value, 4);
    return 1;
}
static void sl_make_object(uint32_t obj, uint32_t vtable, uint32_t type) {
    *(uint32_t *)(uintptr_t)obj = vtable;
    *(uint32_t *)(uintptr_t)(obj + 4) = type;
}
// OpenSL ES's object and interface vtables are separate: SLObjectItf_ has
// Realize/Resume/GetState/GetInterface/RegisterCallback (slots 0..4), while
// SLEngineItf_ has CreateAudioPlayer at slot 2 and CreateOutputMix at slot 7
// (the NDK's Android OpenSLES.h extends both). CRI calls exactly those:
//   0x815e4  ldr ip,[vtable,#28]  ; engine->CreateOutputMix
//   0x81d48  ldr r5,[vtable,#8]   ; engine->CreateAudioPlayer
static void sl_init(emu *e) {
    if (sl_ready) return;
    sl_ready = 1;
    uint32_t realize = thunk_get(&e->thunks, "sl_realize");
    uint32_t getstate = thunk_get(&e->thunks, "sl_getstate");
    uint32_t getif = thunk_get(&e->thunks, "sl_getinterface");
    uint32_t mkplayer = thunk_get(&e->thunks, "sl_createplayer");
    uint32_t mkmix = thunk_get(&e->thunks, "sl_createmix");
    uint32_t noop = thunk_get(&e->thunks, "sl_noop");
    // Round 246: the player's interface object gets a live buffer queue.
    uint32_t play0 = thunk_get(&e->thunks, "sl_play0");
    uint32_t clr = thunk_get(&e->thunks, "sl_clear");
    uint32_t getst = thunk_get(&e->thunks, "sl_getst");
    uint32_t reg = thunk_get(&e->thunks, "sl_registercallback");
    uint32_t reg4 = thunk_get(&e->thunks, "sl_registercallback4");
    for (int i = 0; i < SL_VTABLE_SLOTS; i++) {
        uint32_t obj = noop, eng = noop;
        if (i == 0) obj = realize;
        else if (i == 2) obj = getstate;
        else if (i == 3) obj = getif;
        if (i == 2) eng = mkplayer;
        else if (i == 7) eng = mkmix;
        *(uint32_t *)(uintptr_t)(SL_VTABLE_OBJECT + i * 4) = obj;
        *(uint32_t *)(uintptr_t)(SL_VTABLE_ENGINE + i * 4) = eng;
        *(uint32_t *)(uintptr_t)(SL_VTABLE_NOOP + i * 4) = noop;
        *(uint32_t *)(uintptr_t)(SL_VTABLE_PLAY + i * 4) = noop;
    }
    *(uint32_t *)(uintptr_t)(SL_VTABLE_PLAY + 0 * 4) = play0;
    *(uint32_t *)(uintptr_t)(SL_VTABLE_PLAY + 1 * 4) = clr;
    *(uint32_t *)(uintptr_t)(SL_VTABLE_PLAY + 2 * 4) = getst;
    *(uint32_t *)(uintptr_t)(SL_VTABLE_PLAY + 3 * 4) = reg;
    // Round 248: SLPlayItf::RegisterCallback is slot 4 (the buffer queue's is slot 3).
    *(uint32_t *)(uintptr_t)(SL_VTABLE_PLAY + 4 * 4) = reg4;
    sl_make_object(SL_OBJ_ENGINE, SL_VTABLE_OBJECT, SL_TYPE_ENGINE);
    sl_make_object(SL_OBJ_MIX, SL_VTABLE_OBJECT, SL_TYPE_MIX);
    sl_make_object(SL_OBJ_PLAYER, SL_VTABLE_OBJECT, SL_TYPE_PLAYER);
    sl_make_object(SL_OBJ_ENGINE_ITF, SL_VTABLE_ENGINE, SL_TYPE_IFACE);
    sl_make_object(SL_OBJ_MIX_ITF, SL_VTABLE_NOOP, SL_TYPE_IFACE);
    sl_make_object(SL_OBJ_PLAY_ITF, SL_VTABLE_PLAY, SL_TYPE_IFACE);
    LOGE("sl: fake OpenSL ES object model ready (engine=%#x object-vtable=%#x "
         "engine-vtable=%#x play-vtable=%#x); player 0 has a real AudioTrack sink",
         SL_OBJ_ENGINE, SL_VTABLE_OBJECT, SL_VTABLE_ENGINE, SL_VTABLE_PLAY);
}

static uint32_t h_slCreateEngine(emu *e) {
    sl_init(e);
    int wrote = sl_write_out(A0, SL_OBJ_ENGINE);
    LOGE("slCreateEngine(pEngine=%#x): fake engine %#x (%s), result 0",
         A0, SL_OBJ_ENGINE, wrote ? "written" : "out-parameter rejected");
    return 0;
}
static uint32_t h_sl_realize(emu *e) { (void)e; return 0; }
static uint32_t h_sl_noop(emu *e) { (void)e; return 0; }
static uint32_t h_sl_getstate(emu *e) {
    (void)e;
    sl_write_out(A1, 2);   // SL_OBJECT_STATE_REALIZED
    return 0;
}
static uint32_t h_sl_getinterface(emu *e) {
    (void)e;
    uint32_t self = A0, iid = A1, out = A2;
    uint32_t type = (self && guest_range_ok(self + 4, 4))
                        ? *(uint32_t *)(uintptr_t)(self + 4) : 0;
    uint32_t obj = SL_OBJ_PLAY_ITF;
    if (type == SL_TYPE_ENGINE) obj = SL_OBJ_ENGINE_ITF;
    else if (type == SL_TYPE_MIX) obj = SL_OBJ_MIX_ITF;
    sl_write_out(out, obj);
    // Round 248: log the IID and the object handed back, so the interfaces can be
    // told apart by IID instead of by the argument heuristic.
    LOGE("sl: getinterface(self=%#x type=%u iid=%#x -> object=%#x, out=%#x)",
         self, type, iid, obj, out);
    return 0;
}

// --- round 246: the buffer-queue sink --------------------------------------
// SLDataFormat_PCM: formatType, numChannels, samplesPerSec (milliHz), bitsPerSample,
// containerSize, channelMask, endianness - seven 32-bit words after the locator;
// SLDataFormat_PCM_EX (formatType 0x2, what CRI actually sends) adds an eighth word,
// `representation`, at offset 28.
static int sl_rd32(uint32_t addr, uint32_t *out) {
    if (!addr || !guest_range_ok(addr, 4)) return 0;
    *out = *(uint32_t *)(uintptr_t)addr;
    return 1;
}

static void sl_make_track(uint32_t src, uint32_t sink) {
    uint32_t loc = 0, fmt = 0;
    if (!sl_rd32(src, &loc) || !sl_rd32(src + 4, &fmt)) {
        LOGE("sl: createplayer: no SLDataSource (src=%#x) - keeping the fake sink", src);
        return;
    }
    // Round 247: print the locator's raw words before trusting numBuffers - the
    // layout is { locatorType, numBuffers, ... } and round 246 read 45 there.
    uint32_t loc0 = 0, loc1 = 0, loc2 = 0;
    sl_rd32(loc, &loc0);
    sl_rd32(loc + 4, &loc1);
    sl_rd32(loc + 8, &loc2);
    uint32_t fmt_type = 0, ch = 0, rate_m = 0, bits = 0;
    uint32_t container = 0, mask = 0, endian = 0, repr = 0;
    sl_rd32(fmt, &fmt_type);
    sl_rd32(fmt + 4, &ch);
    sl_rd32(fmt + 8, &rate_m);
    sl_rd32(fmt + 12, &bits);
    sl_rd32(fmt + 16, &container);
    sl_rd32(fmt + 20, &mask);
    sl_rd32(fmt + 24, &endian);
    sl_rd32(fmt + 28, &repr);
    LOGE("sl: createplayer: locator words [%#x %#x %#x] format=%#x ch=%u rate=%umHz bits=%u "
         "container=%u mask=%#x endian=%u representation=%u (UNTRUSTED: CRI writes only the "
         "7-word PCM layout) (src=%#x sink=%#x)",
         loc0, loc1, loc2, fmt_type, ch, rate_m, bits, container, mask, endian, repr, src, sink);
    // 0x1 = SLDataFormat_PCM, 0x2 = SLDataFormat_PCM_EX.
    if ((fmt_type != 1u && fmt_type != 2u) || loc0 != 0x800007BDu || ch < 1 || ch > 2 ||
        (bits != 8 && bits != 16) || rate_m < 4000000u || rate_m > 192000000u) {
        LOGE("sl: createplayer: unsupported format (see the words above) - keeping the fake sink");
        return;
    }
    int rate = (int)(rate_m / 1000u);
    JNIEnv *env = jnibridge_env();
    if (!env) { LOGE("sl: createplayer: no JNIEnv - keeping the fake sink"); return; }
    jclass cls = (*env)->FindClass(env, "android/media/AudioTrack");
    if (!cls) {
        (*env)->ExceptionClear(env);
        LOGE("sl: AudioTrack class not found - keeping the fake sink");
        return;
    }
    jmethodID ctor = (*env)->GetMethodID(env, cls, "<init>", "(IIIIII)V");
    jmethodID play = (*env)->GetMethodID(env, cls, "play", "()V");
    jmethodID pause = (*env)->GetMethodID(env, cls, "pause", "()V");
    jmethodID head = (*env)->GetMethodID(env, cls, "getPlaybackHeadPosition", "()I");
    jmethodID vol = (*env)->GetMethodID(env, cls, "setVolume", "(F)I");
    jmethodID wr = (*env)->GetMethodID(env, cls, "write", "([BII)I");
    jmethodID gmb = (*env)->GetStaticMethodID(env, cls, "getMinBufferSize", "(III)I");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (!ctor || !wr) {
        (*env)->DeleteLocalRef(env, cls);
        LOGE("sl: AudioTrack methods missing (ctor=%d write=%d) - keeping the fake sink",
             ctor ? 1 : 0, wr ? 1 : 0);
        return;
    }
    int chan_cfg = (ch == 1) ? 0x4 : 0xC;          // CHANNEL_OUT_MONO / STEREO
    int afmt;
    const char *enc_name;
    // Round 248: the PCM_EX representation word is NOT trusted - CRI sets
    // formatType=2 but writes only the 7-word PCM layout, so offset 28 reads
    // garbage (0xE1.. in round 247). Choose from bits/container only.
    if (bits == 8) { afmt = 3; enc_name = "PCM_8BIT"; }    // ENCODING_PCM_8BIT
    else           { afmt = 2; enc_name = "PCM_16BIT"; }   // ENCODING_PCM_16BIT
    int frame = (int)ch * (int)(bits / 8);
    int minbuf = gmb ? (int)(*env)->CallStaticIntMethod(env, cls, gmb, rate, chan_cfg, afmt) : -1;
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    int buf = rate * frame / 10;                   // 100 ms
    if (buf < 4096) buf = 4096;
    if (minbuf > 0 && buf < minbuf) buf = minbuf;
    jobject t = (*env)->NewObject(env, cls, ctor, 3 /*STREAM_MUSIC*/, rate,
                                  chan_cfg, afmt, buf, 1 /*MODE_STREAM*/);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (!t) {
        (*env)->DeleteLocalRef(env, cls);
        LOGE("sl: AudioTrack ctor failed rate=%d ch=%d bits=%d enc=%s - keeping the fake sink",
             rate, (int)ch, (int)bits, enc_name);
        return;
    }
    // Round 249: do NOT play at creation. CRI sends SetPlayState(STOPPED=1) right after
    // creating the player and later PLAYING=3; the state is honoured in h_sl_play0.
    sl_sink.track = (*env)->NewGlobalRef(env, t);
    sl_sink.write_m = wr;
    sl_sink.play_m = play;
    sl_sink.pause_m = pause;
    sl_sink.head_m = head;
    sl_sink.vol_m = vol;
    sl_sink.rate = rate;
    sl_sink.channels = (int)ch;
    sl_sink.bits = (int)bits;
    sl_sink.buffers = (int)loc1;
    sl_sink.created = 1;
    sl_sink.play_state = 1;      // SL_PLAYSTATE_STOPPED
    sl_sink.paused = 1;
    LOGE("sl: AudioTrack created rate=%d ch=%d bits=%d enc=%s buffers=%u bufferBytes=%d "
         "minBuffer=%d track=%p write=%d head=%d play=%d pause=%d vol=%d (representation ignored)",
         rate, (int)ch, (int)bits, enc_name, loc1, buf, minbuf, (void *)sl_sink.track,
         wr ? 1 : 0, head ? 1 : 0, play ? 1 : 0, pause ? 1 : 0, vol ? 1 : 0);
    // Round 247: are CRI's 512-byte enqueues enough to keep the track fed?
    LOGE("sl: 512-byte enqueues are %s getMinBufferSize(%d): %d vs %d",
         (minbuf > 512) ? "BELOW" : "at-or-above", minbuf, 512, minbuf);
    (*env)->DeleteLocalRef(env, t);
    (*env)->DeleteLocalRef(env, cls);
}

static uint32_t h_sl_enqueue(emu *e) {
    uint32_t self = A0, buf = A1, size = A2;
    if (!buf || size == 0 || size > (1u << 20) || !guest_range_ok(buf, size)) {
        LOGE("sl: Enqueue rejected buf=%#x size=%u", buf, size);
        return 0;
    }
    if (!sl_sink.track || !sl_sink.write_m) {
        // Round 253 (port64 CRI host test): without a JVM there is no AudioTrack, but
        // returning early here also stops the buffer-queue callback, so CRI primes the
        // queue once and then waits forever. Consume the buffer immediately (the callback
        // below refills the queue) and count its content, which is the cheap proof that
        // the decoder produced real PCM rather than silence.
        static int once;
        if (!once) { once = 1; LOGE("sl: Enqueue(%u) with no AudioTrack - consumed immediately", size); }
        const uint8_t *p = (const uint8_t *)(uintptr_t)buf;
        long nz = 0, peak = 0;
        for (uint32_t i = 0; i < size; i++) if (p[i]) nz++;
        for (uint32_t i = 0; i + 1 < size; i += 2) {
            int v = (int)(int16_t)(p[i] | ((uint16_t)p[i + 1] << 8));
            if (v < 0) v = -v;
            if (v > peak) peak = v;
        }
#ifndef __ANDROID__
        {   // host test: CRI_PCM_OUT=<file> keeps the PCM (HLE vs emulated comparison, crihle.c)
            static FILE *pcm; static int tried;
            if (!tried) { tried = 1; const char *f = getenv("CRI_PCM_OUT"); if (f) pcm = fopen(f, "wb"); }
            if (pcm) { fwrite(p, 1, size, pcm); fflush(pcm); }
            // CRI_PCM_PACE=1: consume at realtime (44.1 kHz stereo s16) so emulated and HLE
            // runs render at the same speed; CRI's server thread runs on wall-clock time, so
            // unpaced runs place events at different stream positions.
            static int pace = -1;
            if (pace < 0) { const char *v = getenv("CRI_PCM_PACE"); pace = v && *v == '1'; }
            if (pace) {
                emu_exec_suspend();
                struct timespec ts = { 0, (long)((uint64_t)size * 1000000000ull / 176400u) };
                nanosleep(&ts, NULL);
                emu_exec_resume();
            }
        }
#endif
        sl_sink.enqueues++;
        sl_sink.stat_nonzero += nz;
        sl_sink.stat_samples += size;
        sl_sink.stat_buffers++;
        if (peak > sl_sink.stat_peak) sl_sink.stat_peak = peak;
        if (sl_sink.enqueues <= 5 || (sl_sink.enqueues % 200) == 0)
            LOGE("sl: no-track enqueue #%d %u bytes (nonzero %ld/%u, peak %ld)",
                 sl_sink.enqueues, size, nz, size, peak);
        goto refill;
    }
    JNIEnv *env = jnibridge_env();
    if (!env) return 0;
    jbyteArray arr = (*env)->NewByteArray(env, (jsize)size);
    if (!arr) {
        (*env)->ExceptionClear(env);
        LOGE("sl: Enqueue: NewByteArray(%u) failed", size);
        return 0;
    }
    (*env)->SetByteArrayRegion(env, arr, 0, (jsize)size, (const jbyte *)(uintptr_t)buf);
    // Port64: AudioTrack.write in streaming mode blocks once the track buffer is full.
    // Without releasing the global exec lock, the game's main thread waits behind this
    // for the whole write and the frame rate collapses (the loading screen went from
    // ~30 s to minutes). Suspend/resume around the blocking JNI call.
    emu_exec_suspend();
    jint w = (*env)->CallIntMethod(env, sl_sink.track, sl_sink.write_m, arr, 0, (jint)size);
    emu_exec_resume();
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        LOGE("sl: AudioTrack.write threw (size=%u)", size);
        w = -1;
    }
    (*env)->DeleteLocalRef(env, arr);
    if (sl_sink.enqueues == 0)
        LOGE("sl: first enqueue %u bytes -> wrote %d", size, (int)w);
    sl_sink.enqueues++;
    if (w > 0) sl_sink.total_bytes += w;
    // Round 249: cheap content check on the buffer just handed to the track - non-zero
    // bytes and peak sample, enough to tell decoded audio from silence or headers.
    {
        const uint8_t *p = (const uint8_t *)(uintptr_t)buf;
        long nz = 0, peak = 0;
        if (sl_sink.bits == 16) {
            const int16_t *s = (const int16_t *)p;
            uint32_t n = size / 2;
            for (uint32_t i = 0; i < n; i++) {
                int v = s[i];
                if (v < 0) v = -v;
                if (v > peak) peak = v;
            }
        }
        for (uint32_t i = 0; i < size; i++) if (p[i]) nz++;
        if (sl_sink.bits != 16) {
            for (uint32_t i = 0; i < size; i++) { int v = p[i]; if (v > peak) peak = v; }
        }
        sl_sink.stat_nonzero += nz;
        sl_sink.stat_samples += size;
        if (peak > sl_sink.stat_peak) sl_sink.stat_peak = peak;
        sl_sink.stat_buffers++;
        // Round 250: keep the first 100 buffers apart from the aggregate, and dump the
        // first few verbatim - if CRI ever produces sound this is where it shows first.
        if (sl_sink.enqueues < 100) {
            sl_sink.stat100_nonzero += nz;
            sl_sink.stat100_bytes += size;
            if (peak > sl_sink.stat100_peak) sl_sink.stat100_peak = peak;
        }
        if (sl_sink.enqueues < 5) {
            const uint32_t *w32 = (const uint32_t *)(uintptr_t)buf;
            LOGE("sl: buffer #%d dump (32 bytes): %08x %08x %08x %08x %08x %08x %08x %08x",
                 sl_sink.enqueues, w32[0], w32[1], w32[2], w32[3],
                 w32[4], w32[5], w32[6], w32[7]);
        }
        if (sl_sink.enqueues == 100)
            LOGE("sl: first 100 buffers content: nonzero %ld/%ld = %.1f%%, peak %ld",
                 sl_sink.stat100_nonzero, sl_sink.stat100_bytes,
                 100.0 * (double)sl_sink.stat100_nonzero /
                     (double)(sl_sink.stat100_bytes ? sl_sink.stat100_bytes : 1),
                 sl_sink.stat100_peak);
    }
    // Round 248: cadence - the total count and bytes over the run say whether the
    // queue is being refilled or starved.
    if (sl_sink.enqueues > 1 && (sl_sink.enqueues <= 6 || (sl_sink.enqueues % 200) == 0))
        LOGE("sl: enqueue #%d %u bytes (wrote %d, total %ld bytes, content: nonzero %ld/%ld = %.1f%%, peak %ld)",
             sl_sink.enqueues, size, (int)w, sl_sink.total_bytes, sl_sink.stat_nonzero,
             sl_sink.stat_samples,
             100.0 * (double)sl_sink.stat_nonzero / (double)(sl_sink.stat_samples ? sl_sink.stat_samples : 1),
             sl_sink.stat_peak);
    // CRI refills the queue from its callback; the emulator supports a nested
    // guest call from a host handler through a temporary CPU, and the depth guard
    // keeps a re-enqueue chain from running away.
refill:
    if (sl_sink.cb_fn && sl_sink.cb_depth < 2) {
        uint32_t args[2];
        args[0] = self;
        args[1] = sl_sink.cb_ctx;
        sl_sink.cb_depth++;
        sl_sink.cb_calls++;
        emu_call(e, sl_sink.cb_fn, args, 2);
        sl_sink.cb_depth--;
        if (sl_sink.cb_calls <= 4)
            LOGE("sl: buffer-queue callback #%d fired (fn=%#x ctx=%#x)",
                 sl_sink.cb_calls, sl_sink.cb_fn, sl_sink.cb_ctx);
    }
    return 0;
}

static uint32_t h_sl_registercallback(emu *e) {
    (void)e;
    uint32_t self = A0, fn = A1, ctx = A2;
    if (fn && guest_range_ok(fn, 4)) {
        sl_sink.cb_fn = fn;
        sl_sink.cb_ctx = ctx;
        sl_sink.cb_slot = 3;
        LOGE("sl: RegisterCallback on slot 3 (buffer queue, self=%#x fn=%#x ctx=%#x)",
             self, fn, ctx);
    } else {
        LOGE("sl: RegisterCallback ignored on slot 3 (self=%#x fn=%#x ctx=%#x)", self, fn, ctx);
    }
    return 0;
}

// Round 248: SLPlayItf puts RegisterCallback at slot 4 (SetPlayState 0, GetPlayState 1,
// GetDuration 2, GetPosition 3, RegisterCallback 4); SLAndroidSimpleBufferQueueItf has it at
// slot 3. The fake model hands the same object to every GetInterface, so both slots must
// register. Which one CRI uses is logged.
static uint32_t h_sl_registercallback4(emu *e) {
    (void)e;
    uint32_t self = A0, fn = A1, ctx = A2;
    if (fn && guest_range_ok(fn, 4)) {
        sl_sink.cb_fn = fn;
        sl_sink.cb_ctx = ctx;
        sl_sink.cb_slot = 4;
        LOGE("sl: RegisterCallback on slot 4 (play interface, self=%#x fn=%#x ctx=%#x)",
             self, fn, ctx);
    } else {
        LOGE("sl: RegisterCallback ignored on slot 4 (self=%#x fn=%#x ctx=%#x)", self, fn, ctx);
    }
    return 0;
}

static uint32_t h_sl_clear(emu *e) { (void)e; return 0; }

// Round 249: a real SLAndroidSimpleBufferQueueState. The AudioTrack's playback head says
// how much of what we wrote has actually been consumed, so outstanding = written - consumed;
// count = outstanding 512-byte buffers, index = the next slot CRI may fill.
static uint32_t h_sl_getst(emu *e) {
    (void)e;
    uint32_t out = A1;
    long head = -1;
    if (sl_sink.track && sl_sink.head_m) {
        JNIEnv *env = jnibridge_env();
        if (env) {
            emu_exec_suspend();
            head = (long)(int32_t)(*env)->CallIntMethod(env, sl_sink.track, sl_sink.head_m);
            emu_exec_resume();
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); head = -1; }
        }
    }
    int frame = sl_sink.channels * (sl_sink.bits / 8);
    if (frame <= 0) frame = 4;
    long consumed = (head > 0) ? head * frame : 0;
    long buffered = sl_sink.total_bytes - consumed;
    if (buffered < 0) buffered = 0;
    int cap = sl_sink.buffers > 0 ? sl_sink.buffers : 45;
    int count = (int)(buffered / 512);
    if (count > cap) count = cap;
    int index = (count < cap) ? count : 0;
    if (out && guest_range_ok(out, 8)) {
        uint32_t st[2];
        st[0] = (uint32_t)count;
        st[1] = (uint32_t)index;
        memcpy((void *)(uintptr_t)out, st, 8);
    }
    sl_sink.getst_calls++;
    if (sl_sink.getst_calls <= 4 || (sl_sink.getst_calls % 200) == 0)
        LOGE("sl: GetState #%d -> count=%d index=%d (wrote %ld bytes, head=%ld frames, buffered=%ld)",
             sl_sink.getst_calls, count, index, sl_sink.total_bytes, head, buffered);
    return 0;
}

// Round 249: honour SetPlayState. OpenSL ES numbers them STOPPED=1, PAUSED=2, PLAYING=3.
static void sl_set_playstate(uint32_t st) {
    if (st < 1 || st > 3) return;
    if (st == (uint32_t)sl_sink.play_state) return;
    JNIEnv *env = jnibridge_env();
    if (!env || !sl_sink.track) return;
    const char *name = (st == 3) ? "PLAYING" : (st == 2) ? "PAUSED" : "STOPPED";
    if (st == 3) {
        if (sl_sink.play_m && sl_sink.paused) {
            (*env)->CallVoidMethod(env, sl_sink.track, sl_sink.play_m);
            sl_sink.paused = 0;
        }
    } else {
        if (sl_sink.pause_m && !sl_sink.paused) {
            (*env)->CallVoidMethod(env, sl_sink.track, sl_sink.pause_m);
            sl_sink.paused = 1;
        }
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (sl_sink.state_logged < 8) {
        sl_sink.state_logged++;
        LOGE("sl: SetPlayState %s (was %d) -> AudioTrack %s",
             name, sl_sink.play_state, sl_sink.paused ? "paused" : "playing");
    }
    sl_sink.play_state = (int)st;
}

// One object stands in for every player interface (the fake model never told the
// IIDs apart), so slot 0 is either SLAndroidSimpleBufferQueueItf::Enqueue or
// SLPlayItf::SetPlayState. Decide by the arguments: Enqueue carries a guest
// pointer plus a size, SetPlayState carries a small state value. Round 248: the
// first six calls are logged with the decision so the split is visible. Round 249:
// the state is honoured, and a value that is neither (0..3) nor a buffer pointer is
// reported as a possible volume call (SLVolumeItf cannot be identified, see round 248).
static uint32_t h_sl_play0(emu *e) {
    uint32_t self = A0, a = A1, b = A2;
    int is_enq = (a && b > 0 && b <= (1u << 20) && guest_range_ok(a, b));
    static int seen;
    if (seen < 6) {
        seen++;
        LOGE("sl: player slot 0 call #%d: %s (self=%#x a=%#x b=%#x)",
             seen, is_enq ? "Enqueue" : (a <= 3 ? "SetPlayState" : "other"), self, a, b);
    }
    if (is_enq) return h_sl_enqueue(e);
    if (a >= 1 && a <= 3) { sl_set_playstate(a); return 0; }
    // Could be SLVolumeItf::SetVolumeLevel(self, SLmillibel): negative mB values.
    int32_t mb = (int32_t)a;
    if (mb <= 0 && mb >= -9600) {
        static int vol_logged;
        JNIEnv *env = jnibridge_env();
        float gain = powf(10.0f, (float)mb / 2000.0f);
        if (env && sl_sink.track && sl_sink.vol_m) {
            (*env)->CallIntMethod(env, sl_sink.track, sl_sink.vol_m, (jfloat)gain);
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        }
        if (vol_logged < 6) {
            vol_logged++;
            LOGE("sl: possible SetVolume slot 0: %d mB -> gain %.3f (self=%#x b=%#x)",
                 mb, (double)gain, self, b);
        }
        return 0;
    }
    return 0;
}

static uint32_t h_sl_createplayer(emu *e) {
    // CreateAudioPlayer(self, pPlayer, pAudioSrc, pAudioSink, numIfaces, ids, req)
    sl_write_out(A1, SL_OBJ_PLAYER);
    sl_make_track(A2, A3);
    return 0;
}
static uint32_t h_sl_createmix(emu *e) {
    (void)e;
    sl_write_out(A1, SL_OBJ_MIX);
    return 0;
}

// GC_suspend_all counts a send as successful unless tkill returns EPERM/ESRCH/
// EINVAL (libmono+0x2c35c4..0x2c3634). So a tkill answered with 0 for a tid that
// resolves to no thread that can receive it makes the collector wait for an ack
// that can never be posted. Each call is logged with the tid as the guest passed
// it, the CPU the shim resolved it to, the disposition, and the return value; the
// last 32 are kept for the thread dump.
#define TKILL_RING 32
typedef struct {
    const char *path;          // "tkill" / "pthread_kill" / "syscall238"
    uint32_t tid;              // exactly what the guest passed
    int sig;
    int cpu_id, via_cpu_id;
    uint32_t cpu_guest_tid;
    const char *match;         // how the tid was resolved
    const char *disp;          // queued / sync / nested / rejected
    uint32_t ret;              // the uint32 the shim returned
} tkill_rec;
static tkill_rec g_tk[TKILL_RING];
static int g_tk_n;
static uint64_t g_tk_calls_;

static void tkill_note(const char *path, uint32_t tid, int sig,
                       const host_sig_trace *t, uint32_t ret) {
    tkill_rec r;
    memset(&r, 0, sizeof r);
    r.path = path;
    r.tid = tid;
    r.sig = sig;
    r.cpu_id = t ? t->cpu_id : -1;
    r.via_cpu_id = t ? t->via_cpu_id : -1;
    r.cpu_guest_tid = t ? t->cpu_guest_tid : 0;
    r.match = (t && t->match) ? t->match : "none";
    r.disp = (t && t->disp) ? t->disp : "none";
    r.ret = ret;
    g_tk[g_tk_n % TKILL_RING] = r;
    g_tk_n++;
    g_tk_calls_++;
    LOGE("tkill #%llu path=%s tid=%u sig=%d -> cpu=%d guest_tid=%u match=%s "
         "disp=%s ret=%u",
         (unsigned long long)g_tk_calls_, path, tid, sig, r.cpu_id,
         r.cpu_guest_tid, r.match, r.disp, ret);
}

void hostlibc_tkill_dump(void) {
    if (!g_tk_n) return;
    int shown = g_tk_n < TKILL_RING ? g_tk_n : TKILL_RING;
    LOGE("tkill ring: %llu calls total, last %d:",
         (unsigned long long)g_tk_calls_, shown);
    for (int k = 0; k < shown; k++) {
        int seq = g_tk_n - shown + k;
        const tkill_rec *r = &g_tk[seq % TKILL_RING];
        LOGE("tkill[%llu] path=%s tid=%u sig=%d -> cpu=%d guest_tid=%u match=%s "
             "disp=%s ret=%u",
             (unsigned long long)(seq + 1), r->path, r->tid, r->sig, r->cpu_id,
             r->cpu_guest_tid, r->match, r->disp, r->ret);
    }
}

static uint32_t h_pthread_kill(emu *e) {
    (void)e;
    int sig = (int)A1;
    host_sig_trace t;
    memset(&t, 0, sizeof t);
    if (sig <= 0 || sig >= GSIG_MAX) {
        t.cpu_id = -1;
        t.via_cpu_id = -1;
        t.match = "n/a";
        t.disp = "rejected(bad signal)";
        tkill_note("tkill", A0, sig, &t, 22);
        return 22;
    }
    if (!host_sig_pending_traced(A0, sig, &t)) {
        tkill_note("tkill", A0, sig, &t, 3);
        return 3;      // ESRCH
    }
    tkill_note("tkill", A0, sig, &t, 0);
    return 0;
}
static uint32_t h_kill(emu *e) {
    (void)e;
    int sig = (int)A1;
    if (sig <= 0 || sig >= GSIG_MAX) return 22;
    // A process-directed signal for our own process: deliver it to the caller.
    host_sig_pending(0, sig);
    LOGE("kill(%d, %d): pending on the calling thread", (int)A0, sig);
    return 0;
}

// libmono imports __system_property_get *directly* (it reads ro.* properties to
// size its GC and to detect the platform). It was missing from the table, so
// every call returned 0 with an empty buffer - and a runtime that believes it is
// running on a device with zero memory or an unknown ABI does not get far.
extern int __system_property_get(const char *name, char *value);

static uint32_t h_system_property_get(emu *e) {
    (void)e;
    if (!guest_str_ok(A0) || !guest_range_ok(A1, 1)) return 0;
    char value[256];
    memset(value, 0, sizeof value);
    int n = __system_property_get((const char *)(uintptr_t)A0, value);
    if (n < 0) n = 0;
    if (n > (int)sizeof value - 1) n = (int)sizeof value - 1;
    if (!guest_range_ok(A1, (uint32_t)n + 1)) return 0;
    memcpy((void *)(uintptr_t)A1, value, (size_t)n + 1);
    return (uint32_t)n;
}
static uint32_t h_retm1(emu *e) { (void)e; return (uint32_t)-1; }
// A noreturn call must actually not return: the code after the call site is
// often a literal pool, so letting the thunk's `bx lr` return runs the CPU into
// data (0xaa16d18c was exactly the first word of one of Mono's pools). Jumping
// the guest to the sentinel unwinds the whole guest call cleanly instead.
static void guest_noreturn(emu *e, const char *what, uint32_t code) {
    LOGE("guest %s(%u): ending the guest call", what, code);
    if (GCPU && GCPU->uc) {
        uint32_t sentinel = EMU_SENTINEL;
        uc_reg_write(GCPU->uc, UC_ARM_REG_PC, &sentinel);
        uc_emu_stop(GCPU->uc);
    }
    if (GCPU) GCPU->stop = 1;
    (void)e;
}

static uint32_t h_exit(emu *e) {
    guest_noreturn(e, "exit", I0);
    return 0;
}
static uint32_t h_pthread_equal(emu *e) { (void)e; return A0 == A1; }
static uint32_t h_pthread_exit(emu *e) {
    // Round 148: bionic runs the thread's cleanup stack and then its pthread key
    // destructors here, and both are how Mono's GC unregisters a dying thread from
    // GC_threads. Skipping them left a dead tid in the collector's table, and the
    // next stop-the-world ran Boehm's suspend handler on the *collector's* stack
    // (which then waited in sigsuspend for a resume signal only the collector could
    // send) - the round-147 freeze.
    hostlibc_thread_exit(e, GCPU, "pthread_exit");
    guest_noreturn(e, "pthread_exit", 0);
    return 0;
}
// The host-side sync objects are created on demand further down; the waits are
// written before them because the binding table references them.
typedef struct sync_obj sync_obj;    // round 144: defined with the sync tables
static pthread_cond_t *sync_cond(emu *e, uint32_t addr, int create);
static pthread_mutex_t *sync_mutex(emu *e, uint32_t addr, int create);
static sync_obj *sync_cond_obj(emu *e, uint32_t addr, int create);
static sync_obj *sync_mutex_obj(emu *e, uint32_t addr, int create);
// Round 142: the pthread_cond_timedwait path is written before the sync tables,
// so wait accounting goes through these helpers (defined with the census). The
// enter call returns the stable object as an opaque cookie, because a cond
// destroyed while the thread is parked has already left the table by the time
// the wait returns.
static void *cond_note_wait_enter(emu *e, uint32_t addr, uint32_t mutex,
                                  uint32_t kind, uint64_t *seq);
static void cond_note_wait_leave(emu *e, void *obj, uint32_t addr, uint64_t seq,
                                 int r, int blocked);
static void cond_ev_mark_blocked(uint64_t seq);
// Round 148: the interruptible acquire and the gate-based condition wait (defined
// with the sync tables; both condition-wait handlers and pthread_mutex_lock call
// them).
static int mutex_lock_sliced(emu *e, pthread_mutex_t *m, const char *why);
static int cond_wait_once(emu *e, sync_obj *o, pthread_mutex_t *m,
                          const struct timespec *ts);

// --- round 118/125: interruptible blocking host calls ------------------------
// A guest thread parked in a host call cannot reach a block boundary, so
// hook_signal() never runs for it. Rounds 118-124 solved that by delivering the
// signal here, inside the wakeup - but that nested the guest handler inside
// another thread's host call and held the global execution lock for the whole
// handler (round 124: the collector deadlocked behind it). Round 125 ends the
// wait instead: a pending signal makes the handler return EINTR, the thread
// returns to guest code, and hook_signal() delivers the signal at the next block
// boundary with the target's own identity/TLS/signal stack.
#define BLOCK_SLICE_MS 20
#define BLOCK_SLICE_NS (BLOCK_SLICE_MS * 1000000LL)

static int64_t host_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

// The guest reads and writes errno through the pointer __errno() returns. Round
// 128: that pointer is per CPU (h_errno -> guest_errno_cell), because a shared
// cell let one thread's EINTR answer another thread's failed open() and made
// Mono's file-map retry loop spin (79,586 opens of one path in 1.69 s). A real
// signal still interrupts a blocking call with EINTR and the guest decides
// whether to restart it - that is how a thread parked in sem_wait reaches its
// next block boundary (round 125). Defined above with guest_errno_cell().

static void blocked_call(emu_cpu *c) {
    if (c) c->blocked_calls++;
}
// One short wakeup: count it and report whether a signal is waiting for this
// thread. 1 means "end the wait with EINTR so the guest resumes and the next
// block boundary can deliver it".
static int blocked_tick(emu_cpu *c) {
    if (!c) return 0;
    c->blocked_wakeups++;
    return emu_sig_pending_on(c);
}
static void blocked_expired(emu_cpu *c) {
    if (c) c->blocked_timeouts++;
}

// --- round 126: sigsuspend must really suspend -------------------------------
// Boehm's suspend handler (libmono+0x2c309c) posts the suspend ack at 0x2c3160,
// stores GC_stop_count and me->[0x0c] = 0, and then loops at
// libmono+0x2c3170..0x2c3198 on `sigsuspend(&suspend_handler_mask)` until
// me->[0x0c] == 24 (SIGXCPU). The handler runs as a delivery, and the delivery
// holds the global execution lock for as long as it runs - so a sigsuspend that
// returns 0 immediately keeps that lock, and the collector, which needs the lock
// to return from emu_exec_resume() inside the ack-wait sem_wait, can never reach
// GC_resume_all() and never sends the SIGXCPU the handler is waiting for. That is
// round 125's cycle: n=1, i=0, sig24=0, ack sem `blocked` frozen, 0 frames.
//
// So this is a real suspension, in the POSIX shape but with the waiting done where
// the execution lock can be given up:
//   * the caller's mask replaces this CPU's mask for the duration (that is
//     sigsuspend's whole purpose - atomically unblock what the caller wants);
//   * the execution lock is released for the whole wait (emu_exec_suspend) and
//     re-taken only to look at this CPU's pending bits (emu_exec_resume), so the
//     collector can run guest code and send SIGXCPU;
//   * the wait is sliced into 20 ms sleeps; a pending signal the mask *blocks* is
//     left pending and does not end the suspension;
//   * the signal that ends it is NOT consumed here. sigsuspend returns -1/EINTR,
//     the handler resumes at the instruction after the call, and hook_signal()
//     delivers the signal at the next block boundary on this same CPU through the
//     round-123 nested route - which is how SIGXCPU reaches the running handler.
#define SUSP_SLICE_MS 20
// Read-only diagnostics for the wait's two deciders: Mono's per-signal handler
// table (mono-signal-handler.c: the installed sa_handler is the trampoline at
// libmono+0x2c3f14, which dispatches through mono_signal_handlers[] at
// libmono+0x39fa9c) and the GC_thread node of this thread. Defined lower down,
// where the GC table helpers live.
static void susp_dump_state(emu *e, emu_cpu *c, const char *why);
static uint32_t h_sigsuspend(emu *e) {
    emu_cpu *c = GCPU;
    (void)e;
    if (!c) return (uint32_t)-1;
    uint32_t mask = 0;
    if (A0 && guest_range_ok(A0, 4)) memcpy(&mask, (const void *)(uintptr_t)A0, 4);
    uint32_t saved = c->sig_mask;
    c->sig_mask = mask;
    // A bionic 32-bit sigset names signals by bit (sig - 1) - SIGXCPU 24 is bit
    // 23 - while pending_sig names them by bit sig (hook_signal uses 1ull << sig),
    // so the mask has to be shifted once before it can be compared with the
    // pending bits. Bit 0 of the result (signal 0) is unused. Signals 33..64 have
    // no bit in a 32-bit set, so the shift leaves them unblocked.
    uint64_t allowed = ~((uint64_t)mask << 1);
    int64_t t0 = host_now_ns();
    __sync_fetch_and_add(&susp_calls_, 1);
    __sync_fetch_and_add(&susp_live_, 1);
    susp_mask_ = mask;
    {
        static int entry_logged;
        if (entry_logged < 8) {
            entry_logged++;
            LOGE("sigsuspend: thread %u mask=%#x (arg=%#x) current=%#x -> suspending "
                 "with the execution lock released", c->id, mask, A0, saved);
            susp_dump_state(e, c, "entry");
        }
    }
    int won = 0, blocked_logged = 0, slow_logged = 0;
    for (;;) {
        uint64_t bits = c->pending_sig;
        if (bits & allowed) { won = 1; break; }
        if (bits && !blocked_logged) {
            // A signal is waiting but the mask blocks it: POSIX keeps waiting, and
            // so do we - it must neither be consumed nor end the suspension.
            blocked_logged = 1;
            __sync_fetch_and_add(&susp_blocked_, 1);
            LOGE("sigsuspend: thread %u has pending=%#x but mask %#x blocks it; "
                 "staying suspended", c->id, (unsigned long long)bits, mask);
        }
        c->sig_suspended = 1;
        emu_exec_suspend();
        {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = SUSP_SLICE_MS * 1000000L;
            nanosleep(&ts, 0);
        }
        emu_exec_resume();
        c->sig_suspended = 0;
        __sync_fetch_and_add(&susp_sleeps_, 1);
        if (!slow_logged) {
            int64_t el = (host_now_ns() - t0) / 1000000;
            if (el >= 2000) {
                slow_logged = 1;
                LOGE("sigsuspend: thread %u still suspended after %lld ms "
                     "(pending=%#x mask=%#x, allowed=%#llx); the lock is released",
                     c->id, (long long)el, (unsigned long long)c->pending_sig, mask,
                     (unsigned long long)allowed);
            }
        }
    }
    __sync_fetch_and_sub(&susp_live_, 1);
    int64_t ms = (host_now_ns() - t0) / 1000000;
    __sync_fetch_and_add(&susp_wakes_, won);
    __sync_fetch_and_add(&susp_total_ms_, ms);
    if (ms > susp_max_ms_) susp_max_ms_ = ms;
    // Leave the signal pending and hand the delivery to the block boundary; the
    // mark makes hook_signal() count the delivery this suspension waited for.
    if (won) c->sig_woke = 1;
    c->sig_mask = saved;
    {
        static int wake_logged;
        if (won && (wake_logged < 8 || ms >= 200)) {
            if (wake_logged < 8) wake_logged++;
            LOGE("sigsuspend: thread %u woke after %lld ms (pending=%#x mask=%#x) "
                 "-> -1/EINTR, signal left pending for the block-boundary delivery",
                 c->id, (long long)ms, (unsigned long long)c->pending_sig, mask);
            susp_dump_state(e, c, "wake");
        }
    }
    guest_set_errno(EINTR);
    return (uint32_t)-1;
}

// Logs the first sem_wait that actually blocks: the guest address of the
// semaphore and the state of every other thread, so the report can name who
// should post it instead of guessing.
static void first_sem_block_log(emu *e, uint32_t addr) {
    static int logged;
    if (logged) return;
    logged = 1;
    char b[400];
    int off = 0;
    for (int i = -1; i < EMU_MAX_THREADS; i++) {
        emu_cpu *c = i < 0 ? &e->main_cpu : e->cpus[i];
        if (!c) continue;
        int w = snprintf(b + off, sizeof b - (size_t)off, " %u:%s%#x", c->id,
                         c->in_emu ? "in_emu@" : "idle@", c->pc);
        if (w <= 0 || off + w >= (int)sizeof b) break;
        off += w;
    }
    b[off] = 0;
    LOGE("first blocking sem_wait: thread %u sem=%#x; threads:%s",
         GCPU ? GCPU->id : 0, addr, b);
}


// cond, mutex, timespec (32-bit time_t), [clock]. `relative` is the bionic
// `_np` form, whose timespec is a duration from now.
static uint32_t h_cond_timedwait(emu *e, int relative) {
    // Round 148: the wait goes through the object's gate (cond_wait_once), so the
    // guest mutex is re-taken by an acquire that can deliver a pending suspend.
    sync_obj *oc = sync_cond_obj(e, A0, 1);
    pthread_mutex_t *m = sync_mutex(e, A1, 1);
    if (!oc || !m) return 22;   // EINVAL
    uint32_t sec = 0, nsec = 0;
    if (A2) {
        memcpy(&sec, (const void *)(uintptr_t)A2, 4);
        memcpy(&nsec, (const void *)(uintptr_t)(A2 + 4), 4);
    }
    int64_t delta_ns = (int64_t)sec * 1000000000LL + (int64_t)nsec;
    if (!relative) {
        // Absolute deadline on some clock; subtract now so it becomes a duration.
        clockid_t clk = (clockid_t)A3;
        if (clk != CLOCK_REALTIME && clk != CLOCK_MONOTONIC)
            clk = CLOCK_REALTIME;
        struct timespec now;
        clock_gettime(clk, &now);
        delta_ns -= (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
    }
    if (delta_ns < 0) delta_ns = 0;
    int64_t deadline = host_now_ns() + delta_ns;
    uint64_t ev_seq = 0;
    void *obj = cond_note_wait_enter(e, A0, A1, 4, &ev_seq);   // T: timedwait
    int blocked = 0;
    emu_exec_suspend();
    blocked_call(GCPU);
    int r = 0;
    for (;;) {
        int64_t now = host_now_ns();
        int64_t left = deadline - now;
        if (left < 0) left = 0;
        int64_t when = now + (left < BLOCK_SLICE_NS ? left : BLOCK_SLICE_NS);
        struct timespec ts;
        ts.tv_sec = (time_t)(when / 1000000000LL);
        ts.tv_nsec = (long)(when % 1000000000LL);
        r = cond_wait_once(e, oc, m, &ts);
        if (r == 0) break;
        if (r != ETIMEDOUT) break;
        if (!blocked) {
            blocked = 1;
            cond_ev_mark_blocked(ev_seq);
        }
        // Round 125: a pending guest signal ends the wait; the guest resumes and
        // hook_signal() delivers the signal at its next block boundary.
        if (blocked_tick(GCPU)) {
            r = EINTR;
            break;
        }
        if (host_now_ns() >= deadline) {
            blocked_expired(GCPU);
            r = ETIMEDOUT;
            break;
        }
    }
    emu_exec_resume();
    cond_note_wait_leave(e, obj, A0, ev_seq, r, blocked);
    return (uint32_t)r;
}
static uint32_t h_pthread_cond_timedwait(emu *e) { return h_cond_timedwait(e, 0); }
static uint32_t h_pthread_cond_timedwait_np(emu *e) { return h_cond_timedwait(e, 1); }
// read/write can block on a pipe the other guest thread feeds, so they must not
// hold the execution lock while they wait.
// pread/pread64 were missing entirely. Mono reads its assembly images with
// pread64(fd, buf, count, offset), and a 64-bit argument that cannot start on an
// even register (here the 4th) is passed on the *stack* by the ARM ABI - so the
// offset arrives in the first two stack words and not in r3.
static uint32_t h_pread(emu *e) {
    emu_exec_suspend();
    int64_t t0 = io_now_ns();
    ssize_t n = pread(I0, P1, A2, (off_t)(int32_t)A3);
    io_record(I0, IO_READ, n > 0 ? (uint64_t)n : 0, io_now_ns() - t0);
    emu_exec_resume();
    if (n > 0) emu_copylog("pread", A1, 0, (uint32_t)n);
    if (I0 == g_asset_fd)
        LOGE("pread(fd %d, buf=%#x, want=%u, off=%d) -> %d", I0, A1, A2, (int32_t)A3,
             (int)n);
    return (uint32_t)n;
}
static uint32_t h_pread64(emu *e) {
    uint64_t off = (uint64_t)A4 | ((uint64_t)A5 << 32);
    emu_exec_suspend();
    int64_t t0 = io_now_ns();
    ssize_t n = pread(I0, P1, A2, (off_t)off);
    io_record(I0, IO_READ, n > 0 ? (uint64_t)n : 0, io_now_ns() - t0);
    emu_exec_resume();
    if (n > 0) emu_copylog("pread64", A1, 0, (uint32_t)n);
    if (I0 == g_asset_fd)
        LOGE("pread64(fd %d, buf=%#x, want=%u, off=%llu) -> %d", I0, A1, A2,
             (unsigned long long)off, (int)n);
    return (uint32_t)n;
}
static uint32_t h_pwrite(emu *e) {
    ssize_t n = pwrite(I0, P1, A2, (off_t)(int32_t)A3);
    return (uint32_t)n;
}
static uint32_t h_pwrite64(emu *e) {
    uint64_t off = (uint64_t)A4 | ((uint64_t)A5 << 32);
    return (uint32_t)pwrite(I0, P1, A2, (off_t)off);
}

static uint32_t h_read(emu *e) {
    (void)e;
    emu_exec_suspend();
    blocked_call(GCPU);
    ssize_t n = -1;
    for (;;) {
        struct pollfd pfd;
        pfd.fd = I0;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, BLOCK_SLICE_MS);
        if (pr > 0) {
            // Only the read itself is charged to the descriptor: the 20 ms poll
            // slices above are the idle wait, not file-layer time (round 134).
            int64_t t0 = io_now_ns();
            n = read(I0, P1, A2);
            io_record(I0, IO_READ, n > 0 ? (uint64_t)n : 0, io_now_ns() - t0);
            break;
        }
        if (pr == 0 || errno == EINTR) {
            // Round 125: end the wait so the guest reaches a block boundary and
            // the pending signal is delivered there.
            if (blocked_tick(GCPU)) {
                guest_set_errno(EINTR);
                n = -1;
                break;
            }
            continue;
        }
        n = (ssize_t)pr;
        break;
    }
    emu_exec_resume();
    if (n < 0) guest_errno_from_host();
    if (n > 0) emu_copylog("read", A1, 0, (uint32_t)n);
    if (cfg_nfd_ > 0) config_note_read(I0, A2, (int)n, (const void *)(uintptr_t)A1);
    if (I0 == g_asset_fd) {
        // Round 194: the offset this read started at. Without it we cannot tell
        // whether the engine asked for the right ranges and got them (data wrong)
        // or we served the ranges wrongly - round 193 could show only totals per
        // open. Taken after the read and reduced by n, so it is exact.
        long long pos = (long long)lseek(I0, 0, SEEK_CUR);
        LOGE("read(asset fd %d gen=%d, off=%lld, buf=%#x, want=%u) -> %d", I0,
             (I0 == g_asset_gen_of_fd ? g_asset_gen : -1),
             pos >= 0 ? pos - (long long)n : -1LL, A1, A2, (int)n);
    }
    return (uint32_t)n;
}
static uint32_t h_write(emu *e) {
    (void)e;
    // stdout/stderr of an Android app go nowhere, and the guest's diagnostic
    // output is the most useful thing in the log: Mono and Unity print *why*
    // they abort there. Send it to logcat instead of dropping it.
    if ((I0 == 1 || I0 == 2) && A2 && guest_range_ok(A1, A2)) {
        char buf[1024];
        uint32_t n = A2 < sizeof buf - 1 ? A2 : (uint32_t)sizeof buf - 1;
        memcpy(buf, (const void *)(uintptr_t)A1, n);
        buf[n] = 0;
        for (uint32_t i = 0; i < n; i++)
            if (buf[i] == '\n') buf[i] = ' ';
        __android_log_write(ANDROID_LOG_ERROR, "guest", buf);
        return A2;
    }
    emu_exec_suspend();
    ssize_t n = write(I0, (const void *)(uintptr_t)A1, A2);
    emu_exec_resume();
    if (n < 0) guest_errno_from_host();
    return (uint32_t)n;
}
static uint32_t h_writev(emu *e) { return (uint32_t)writev(I0, (const struct iovec *)(uintptr_t)A1, I2); }
static uint32_t h_lseek(emu *e) {
    int64_t t0 = io_now_ns();
    off_t r = lseek(I0, (off_t)(int32_t)A1, I2);
    io_record(I0, IO_LSEEK, 0, io_now_ns() - t0);
    if (r < 0) guest_errno_from_host();
    if (I0 == g_asset_fd)
        LOGE("lseek(asset fd %d, %d, %d) -> %lld", I0, (int32_t)A1, I2, (long long)r);
    return (uint32_t)r;
}
static uint32_t h_close(emu *e) {
    // Round 155: an accepted connection that is closed without a shutdown still
    // gets its timing summary (the line is how the round report measures the
    // request->response path, so it must not depend on the guest's close style).
    if (sk_conn_live_) sk_conn_finished(I0, "close");
    int r = close(I0);
    if (r) guest_errno_from_host();
    io_record_close(I0);
    return (uint32_t)r;
}
static uint32_t h_ioctl(emu *e) { return (uint32_t)ioctl(I0, (unsigned long)A1, P2); }
static uint32_t h_poll(emu *e) {
    (void)e;
    int timeout = I2;
    int r = 0;
    if (timeout == 0) {
        emu_exec_suspend();
        r = poll((struct pollfd *)(uintptr_t)A0, (nfds_t)A1, 0);
        emu_exec_resume();
        return (uint32_t)r;
    }
    int64_t deadline = timeout > 0 ? host_now_ns() + (int64_t)timeout * 1000000LL : -1;
    emu_exec_suspend();
    blocked_call(GCPU);
    for (;;) {
        int slice = BLOCK_SLICE_MS;
        if (deadline >= 0) {
            int64_t left = deadline - host_now_ns();
            if (left < 0) left = 0;
            if (left < (int64_t)slice * 1000000LL)
                slice = (int)(left / 1000000LL);
        }
        r = poll((struct pollfd *)(uintptr_t)A0, (nfds_t)A1, slice);
        if (r != 0) break;
        if (blocked_tick(GCPU)) {
            guest_set_errno(EINTR);
            r = -1;
            break;
        }
        if (deadline >= 0 && host_now_ns() >= deadline) {
            blocked_expired(GCPU);
            break;
        }
    }
    emu_exec_resume();
    return (uint32_t)r;
}

// The guest's struct stat is 32-bit: 104 bytes, with 64-bit fields at 8-byte
// boundaries (see bionic arm/stat.h). The host's layout is completely
// different, so every field is translated — and only 104 bytes are touched,
// because callers put this on the stack right next to their saved lr.
#define GUEST_STAT_SIZE 104
static void fill_stat(uint8_t *p, const struct stat *st) {
    memset(p, 0, GUEST_STAT_SIZE);
    uint64_t dev = (uint64_t)st->st_dev, rdev = (uint64_t)st->st_rdev;
    uint64_t size = (uint64_t)st->st_size, blocks = (uint64_t)st->st_blocks;
    uint64_t ino = (uint64_t)st->st_ino;
    memcpy(p + 0, &dev, 8);
    *(uint32_t *)(p + 12) = (uint32_t)st->st_ino;          // __st_ino
    *(uint32_t *)(p + 16) = (uint32_t)st->st_mode;
    *(uint32_t *)(p + 20) = (uint32_t)st->st_nlink;
    *(uint32_t *)(p + 24) = (uint32_t)st->st_uid;
    *(uint32_t *)(p + 28) = (uint32_t)st->st_gid;
    memcpy(p + 32, &rdev, 8);
    memcpy(p + 48, &size, 8);
    *(uint32_t *)(p + 56) = (uint32_t)st->st_blksize;
    memcpy(p + 64, &blocks, 8);
    *(uint32_t *)(p + 72) = (uint32_t)st->st_atime;
    *(uint32_t *)(p + 80) = (uint32_t)st->st_mtime;
    *(uint32_t *)(p + 88) = (uint32_t)st->st_ctime;
    memcpy(p + 96, &ino, 8);
}

static uint32_t h_fstat(emu *e) {
    struct stat st;
    if (fstat(I0, &st)) { guest_errno_from_host(); return (uint32_t)-1; }
    fill_stat((uint8_t *)(uintptr_t)A1, &st);
    // Mono issues exactly one `read(fd, buf, 0)` on the corlib and then declares
    // the image invalid, which is what a guest that saw st_size == 0 would do.
    if (I0 == g_asset_fd && A1)
        LOGE("fstat(asset fd %d) -> size=%lld, buf[+48]=%llu buf[+44]=%u",
             I0, (long long)st.st_size,
             (unsigned long long)*(uint64_t *)(uintptr_t)(A1 + 48),
             *(uint32_t *)(uintptr_t)(A1 + 44));
    return 0;
}

static uint32_t h_stat(emu *e) {
    struct stat st;
    int cfg = config_path(C0);
    // The same APK-path redirect as open(): Mono stats the assembly before
    // reading it, and an unredirected stat of "<apk>/assets/..." fails, so it
    // sizes the image at 0 and issues a single `read(fd, buf, 0)` - which is
    // precisely what it was doing right before reporting an invalid CIL image.
    const char *alt = C0 ? redirect_apk_asset(e, C0) : 0;
    int rc;
    if (!C0) { rc = 1; guest_set_errno(EFAULT); }
    else { rc = stat(alt ? alt : C0, &st); if (rc) guest_errno_from_host(); }
    if (cfg) {
        cfg_stat_++;
        LOGE("config stat: \"%s\"%s%s%s -> rc=%d errno=%d size=%lld", C0 ? C0 : "(null)",
             alt ? " [redirected to " : "", alt ? alt : "", alt ? "]" : "", rc,
             rc ? errno : 0, rc ? -1LL : (long long)st.st_size);
    }
    if (rc && C0 && strstr(C0, ".apk/assets/"))
        LOGE("stat(\"%s\") failed; the assembly will look empty", C0);
    if (!rc && alt)
        LOGE("stat(\"%s\") -> \"%s\": %lld bytes", C0, alt, (long long)st.st_size);
    if (e->trace) LOGE("stat(\"%s\") -> %d", C0 ? C0 : "?", rc);
    if (rc) return (uint32_t)-1;
    fill_stat((uint8_t *)(uintptr_t)A1, &st);
    return 0;
}

// The guest reaches some kernel services only through `syscall(...)`, and Mono's
// Boehm GC sends its stop-the-world signals that way (tgkill/tkill), so returning
// -1 for everything left the collector waiting for acknowledgements that could
// never arrive.
extern int host_sig_pending(uint32_t thread_id, int sig);

static uint32_t h_syscall(emu *e) {
    (void)e;
    uint32_t nr = A0;
    switch (nr) {
    case 238:                   // tkill(tid, sig)     - ARM
    case 268: {                 // tgkill(tgid, tid, sig)
        uint32_t tid = (nr == 238) ? A1 : A2;
        int sig = (int)((nr == 238) ? A2 : A3);
        const char *path = nr == 238 ? "syscall238" : "syscall268";
        host_sig_trace t;
        memset(&t, 0, sizeof t);
        if (sig <= 0 || sig >= 64) {
            t.cpu_id = -1;
            t.via_cpu_id = -1;
            t.match = "n/a";
            t.disp = "rejected(bad signal)";
            tkill_note(path, tid, sig, &t, 0);
            return 0;
        }
        // Round 124: the return value was deliberately left at 0 so the probe
        // measured the existing behaviour. Round 148: the resolution's answer is
        // now honoured, because it changed a real outcome - a send to a thread that
        // has already exited must be ESRCH (3), the errno Mono's GC_suspend_all
        // decrements its ack count for (libmono+0x2c362c). Answering 0 there is
        // what left the collector waiting for an acknowledgement from a host thread
        // that no longer existed.
        if (!host_sig_pending_traced(tid, sig, &t)) {
            tkill_note(path, tid, sig, &t, 3);
            return (uint32_t)-3;      // -ESRCH
        }
        tkill_note(path, tid, sig, &t, 0);
        return 0;
    }
    }
    if (nr == 224) return (uint32_t)gettid();
    if (nr == 20) return (uint32_t)getpid();
    LOGE("syscall(%u) unhandled (a1=%#x a2=%#x a3=%#x)", nr, A1, A2, A3);
    return (uint32_t)-1;
}

static uint32_t h_dlopen(emu *e) { return emu_dlopen(e, C0, I1); }
static uint32_t h_dlsym(emu *e) {
    uint32_t a = emu_dlsym(e, A0, C1);
    // Which symbols a library resolves dynamically is one of the few ways to
    // see what a stripped library is about to call.
    if (e->trace) LOGE("dlsym(%#x, \"%s\") -> %#x", A0, C1 ? C1 : "?", a);
    return a;
}
static uint32_t h_dlclose(emu *e) { (void)e; return 0; }
static uint32_t h_dlerror(emu *e) {
    const char *msg = emu_dlerror(e);
    uint32_t buf = data_base() + D_STRBUF + 1024;
    snprintf((char *)(uintptr_t)buf, 128, "%s", msg ? msg : "");
    return *msg ? buf : 0;
}

// Claim every CPU feature: the guest is running on real hardware, so anything
// the host has, translated code can use.
static uint32_t h_getauxval(emu *e) {
    (void)e;
    switch (I0) {
        case 16: return 0xFFFFFFFFu;   // AT_HWCAP
        case 26: return 0xFFFFFFFFu;   // AT_HWCAP2
        default: return 0;
    }
}

static uint32_t guest_str_dup(emu *e, const char *s) {
    size_t n = strlen(s) + 1;
    uint32_t p = emu_alloc(e, (uint32_t)n);
    if (p) memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

static uint32_t h_getenv(emu *e) {
    // Mono's Boehm GC sizes its heap from the host's physical memory and then
    // asks mmap for a single reservation; on this device that came out as
    // 3.78 GB, which no 32-bit arena can provide, so the collector aborted with
    // "Bad GET_MEM arg". Boehm reads these two variables at init, so answer
    // them with sizes the guest can actually have.
    if (C0) {
        // Let Mono report the failing type / assembly itself. Only inside our
        // runtime (an existing host value wins) and only once, so the log says
        // why these variables are suddenly set. guest_str_dup returns a stable
        // arena copy, which Mono may cache.
        static int mono_logged_ = 0;
        if (!strcmp(C0, "MONO_LOG_LEVEL") && !getenv("MONO_LOG_LEVEL")) {
            if (!mono_logged_++) LOGE("injecting MONO_LOG_LEVEL=debug, MONO_LOG_MASK=type,asm");
            return guest_str_dup(e, "debug");
        }
        if (!strcmp(C0, "MONO_LOG_MASK") && !getenv("MONO_LOG_MASK"))
            return guest_str_dup(e, "type,asm");
        if (!strcmp(C0, "MONO_LOG_LEVEL") && getenv("MONO_LOG_LEVEL"))
            return 0;   // fall through to the host value below
        if (!strcmp(C0, "GC_MAXIMUM_HEAP_SIZE"))
            return guest_str_dup(e, "268435456");      // 256 MB
        if (!strcmp(C0, "GC_INITIAL_HEAP_SIZE"))
            return guest_str_dup(e, "67108864");       // 64 MB
        if (!strcmp(C0, "GC_DONT_GC") || !strcmp(C0, "GC_PRINT_STATS"))
            return 0;
    }
    const char *v = getenv(C0);
    if (!v) return 0;
    uint32_t buf = data_base() + D_STRBUF + 512;
    snprintf((char *)(uintptr_t)buf, 512, "%s", v);
    return buf;
}

// ---------------------------------------------------------------------------
// memory and strings
// ---------------------------------------------------------------------------

// A failed allocation is the difference between a frame and no frame, so the
// size that could not be served is worth printing: it says which class of block
// runs out (round 86: the render loop's failure is not the malloc(8) the fault
// history suggests, so measure instead of assuming).
static int alloc_fail_logged_;
static uint32_t h_malloc(emu *e) {
    uint32_t p = emu_alloc(e, A0);
    if (!p && A0 && alloc_fail_logged_ < 60) {
        alloc_fail_logged_++;
        LOGE("malloc(%u) failed", A0);
    }
    return p;
}
static uint32_t h_calloc(emu *e) {
    // Overflow has to be caught here: wrapping would hand back a block far
    // smaller than the caller believes it owns.
    uint64_t n = (uint64_t)A0 * (uint64_t)A1;
    if (n > 0x7fffffffu) { LOGE("calloc(%u, %u) overflows", A0, A1); return 0; }
    uint32_t p = emu_alloc(e, (uint32_t)n);
    if (p) {
        emu_copylog("calloc", p, 0, (uint32_t)n);
        memset((void *)(uintptr_t)p, 0, (size_t)n);
    }
    return p;
}
static uint32_t h_realloc(emu *e) {
    uint32_t p = emu_realloc(e, A0, A1);
    if (!p && A1 && alloc_fail_logged_ < 60) {
        alloc_fail_logged_++;
        LOGE("realloc(%#x, %u) failed", A0, A1);
    }
    return p;
}
static uint32_t h_free(emu *e) { emu_free(e, A0); return 0; }
static uint32_t h_memalign(emu *e) {
    uint32_t p = emu_alloc_aligned(e, A0, A1);
    if (!p && A1 && alloc_fail_logged_ < 60) {
        alloc_fail_logged_++;
        LOGE("memalign(%u, %u) failed", A0, A1);
    }
    return p;
}
static uint32_t h_posix_memalign(emu *e) {
    uint32_t p = emu_alloc_aligned(e, A1, A2);
    if (!p) return ENOMEM;
    *(uint32_t *)(uintptr_t)A0 = p;
    return 0;
}
static uint32_t h_mallinfo(emu *e) {
    uint32_t hidden = A0;   // struct mallinfo is returned through memory
    emu_copylog("mallinfo", hidden, 0, 40);
    memset((void *)(uintptr_t)hidden, 0, 40);
    return hidden;
}
// A bulk copy that lands in a guest stack frame. The CPU store hook never sees
// these (the copy runs on the host), so a string that turns up in a stack slot
// without any guest store is otherwise untraceable.
static void note_stack_copy(const char *what, uint32_t dst, uint32_t src,
                            uint32_t n) {
    emu *e = GCPU ? GCPU->e : 0;
    if (!armhost_memwatch || !e || !e->arena) return;
    uint32_t base = (uint32_t)(uintptr_t)e->arena;
    if (dst < base + 0x09000000u || dst >= base + e->arena_size) return;
    const char *s = (const char *)(uintptr_t)src;
    int printable = src >= base && src < base + e->arena_size;
    if (printable) {
        for (int i = 0; i < 48; i++) {
            char ch = s[i];
            if (!ch) break;
            if (ch < 32 || ch > 126) { printable = 0; break; }
        }
    }
    if (printable)
        LOGE("%s(dst=%#x, src=%#x, %u) src=\"%.48s\"", what, dst, src, n, s);
    else
        LOGE("%s(dst=%#x, src=%#x, %u)", what, dst, src, n);
}

static uint32_t h_memcpy(emu *e) {
    if (!guest_range_ok(A0, A2) || !guest_range_ok(A1, A2)) {
        LOGE("memcpy(dst=%#x, src=%#x, %u): outside the arena", A0, A1, A2);
        return A0;
    }
    emu_copylog("memcpy", A0, A1, A2);
    note_stack_copy("memcpy", A0, A1, A2);
    memcpy(P0, P1, A2);
    return A0;
}
static uint32_t h_memclr(emu *e) {
    if (!guest_range_ok(A0, A1)) { LOGE("memclr(%#x, %u): outside the arena", A0, A1); return A0; }
    emu_copylog("memclr", A0, 0, A1);
    memset(P0, 0, A1);
    return A0;
}
// ARM RTABI: __aeabi_memset(void *dest, size_t n, int c) - the length and the
// fill byte are swapped relative to memset()! Forwarding it to memset() with the
// same registers writes `c` bytes of the value `n`, which for the guest's
// "fill 12 bytes with 0xAA" idiom meant *170 bytes of 0x0C* - and that is where
// the 0x0C0C0C0C structures in this runtime came from.
static uint32_t h_aeabi_memset(emu *e) {
    if (!guest_range_ok(A0, A1)) { LOGE("__aeabi_memset(%#x, %u): outside the arena", A0, A1); return A0; }
    emu_copylog("__aeabi_memset", A0, (uint32_t)A2, A1);
    memset(P0, (int)A2, A1);
    return A0;
}
static uint32_t h_pthread_self(emu *e) {
    (void)e;
    // Boehm's GC_lookup_thread identifies the calling thread by comparing what it
    // reads from /proc/self/task against pthread_self(), and loops for ever when the
    // two disagree (3.1 million host calls in four seconds, round 78). The host tid
    // is the id /proc actually lists, so that is the value to hand out.
    //
    // Round 121: hand out the *CPU's* identity. For a normal thread that is its own
    // host tid; for a signal delivery it is the suspended thread's, because the
    // handler runs on a temporary CPU on the delivering host thread and otherwise
    // looks up the wrong thread (GC_lookup_thread returned 0 and the handler stored
    // through it at 0xc02c3f1c).
    return GCPU ? GCPU->guest_tid : (uint32_t)gettid();
}
static uint32_t h_memmove(emu *e) {
    if (!guest_range_ok(A0, A2) || !guest_range_ok(A1, A2)) {
        LOGE("memmove(%#x, %#x, %u): outside the arena", A0, A1, A2);
        return A0;
    }
    emu_copylog("memmove", A0, A1, A2);
    note_stack_copy("memmove", A0, A1, A2);
    memmove(P0, P1, A2);
    return A0;
}
static uint32_t h_memset(emu *e) {
    if (!guest_range_ok(A0, A2)) {
        LOGE("memset(%#x, %#x, %u): outside the arena", A0, I1, A2);
        return A0;
    }
    emu_copylog("memset", A0, (uint32_t)I1, A2);
    memset(P0, I1, A2);
    return A0;
}
static uint32_t h_memcmp(emu *e) {
    if (!guest_range_ok(A0, A2) || !guest_range_ok(A1, A2)) return 1;
    return (uint32_t)memcmp(P0, P1, A2);
}
static uint32_t h_memchr(emu *e) {
    if (!guest_range_ok(A0, A2)) return 0;
    return (uint32_t)(uintptr_t)memchr(P0, I1, A2);
}
static uint32_t h_strlen(emu *e) {
    if (!guest_str_ok(A0)) { LOGE("strlen(%#x): not a guest string", A0); return 0; }
    size_t n = strlen(C0);
    // Round 136: the positive half of the machine.config measurement. Round 135
    // rejected this address (`strlen(0xbf049be8): not a guest string`) because the
    // probe gave up after 4096 bytes; a string longer than that is now measured.
    // Every string of 20 KiB or more is logged (rate-limited), which is the size
    // range of libunity's embedded machine.config (27,626 bytes at 0xbf049be8 as
    // measured from the file: 0xbe000000 + 0x1049be8).
    if (n > strlen_max_len_) {
        strlen_max_len_ = n;
        strlen_max_addr_ = A0;
    }
    if (n >= 20000 && strlen_max_logged_ < 12) {
        strlen_max_logged_++;
        LOGE("strlen(%#x) -> %zu bytes (a string the round-135 4096-byte probe "
             "made zero-length)", A0, n);
    }
    return (uint32_t)n;
}
static uint32_t h_strcmp(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) {
        LOGE("strcmp(%#x, %#x): not guest strings", A0, A1);
        return 1;
    }
    return (uint32_t)strcmp(C0, C1);
}
static uint32_t h_strncmp(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) return 1;
    return (uint32_t)strncmp(C0, C1, A2);
}
static uint32_t h_strchr(emu *e) {
    if (!guest_str_ok(A0)) return 0;
    return (uint32_t)(uintptr_t)strchr(C0, I1);
}
static uint32_t h_strstr(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) return 0;
    return (uint32_t)(uintptr_t)strstr(C0, C1);
}
static uint32_t h_strspn(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) return 0;
    return (uint32_t)strspn(C0, C1);
}
static uint32_t h_strpbrk(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) return 0;
    return (uint32_t)(uintptr_t)strpbrk(C0, C1);
}
static uint32_t h_strdup(emu *e) {
    if (!guest_str_ok(A0)) return 0;
    uint32_t p = emu_alloc(e, (uint32_t)strlen(C0) + 1);
    if (p) strcpy((char *)(uintptr_t)p, C0);
    return p;
}
static uint32_t h_strsep(emu *e) {
    // char **stringp, const char *delim. The guest's `char *` is a 32-bit word,
    // so it must be read and written as one - casting the slot to char** would
    // touch 8 bytes.
    uint32_t *slot = (uint32_t *)(uintptr_t)A0;
    if (!slot || !*slot) return 0;
    char *s = (char *)(uintptr_t)*slot;
    const char *d = (const char *)(uintptr_t)A1;
    char *hit = d ? strpbrk(s, d) : 0;
    if (hit) {
        *hit = 0;
        *slot = (uint32_t)(uintptr_t)(hit + 1);
    } else {
        *slot = 0;
    }
    return (uint32_t)(uintptr_t)s;
}

static uint32_t h_strncpy(emu *e) {
    note_stack_copy("strncpy", A0, A1, A2);
    if (!guest_range_ok(A0, A2) || !guest_str_ok(A1)) {
        LOGE("strncpy(dst=%#x, src=%#x, %u): bad argument", A0, A1, A2);
        return A0;
    }
    emu_copylog("strncpy", A0, A1, A2);
    strncpy(P0, C1, A2);
    return A0;
}
static uint32_t h_strcpy(emu *e) {
    note_stack_copy("strcpy", A0, A1, guest_str_ok(A1) ? (uint32_t)strlen(C1) : 0);
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) {
        LOGE("strcpy(dst=%#x, src=%#x): bad argument", A0, A1);
        return A0;
    }
    uint32_t n = (uint32_t)strlen(C1) + 1;
    if (!guest_range_ok(A0, n)) { LOGE("strcpy(%#x): destination too small", A0); return A0; }
    emu_copylog("strcpy", A0, A1, n);
    strcpy(P0, C1);
    return A0;
}
static uint32_t h_strcoll(emu *e) {
    if (!guest_str_ok(A0) || !guest_str_ok(A1)) return 1;
    return (uint32_t)strcoll(C0, C1);
}
static uint32_t h_strxfrm(emu *e) {
    if (!guest_range_ok(A0, A2) || !guest_str_ok(A1)) return 0;
    return (uint32_t)strxfrm(P0, C1, A2);
}
static uint32_t h_strtod(emu *e) {
    char *end = 0;
    if (!guest_str_ok(A0)) { ret_f64(e, 0.0); return GCPU->ret; }
    ret_f64(e, strtod(C0, &end));
    store_endptr(e, A1, end);
    return GCPU->ret;
}
static uint32_t h_strtoul(emu *e) {
    char *end = 0;
    if (!guest_str_ok(A0)) return 0;
    unsigned long v = strtoul(C0, &end, I2);
    store_endptr(e, A1, end);
    return (uint32_t)v;
}

static uint32_t h_strerror(emu *e) {
    // The host string must be copied into the arena before the guest sees it.
    const char *s = strerror(I0);
    uint32_t buf = data_base() + D_STRBUF;
    snprintf((char *)(uintptr_t)buf, 512, "%s", s ? s : "error");
    return buf;
}

static uint32_t h_setlocale(emu *e) {
    const char *r = setlocale(I0, C1);
    uint32_t buf = data_base() + D_LOCALE;
    snprintf((char *)(uintptr_t)buf, 64, "%s", r ? r : "C");
    return buf;
}

// ---------------------------------------------------------------------------
// math (softfp: arguments arrive as bit patterns in core registers)
// ---------------------------------------------------------------------------

#define H_F1F(fn) static uint32_t h_##fn(emu *e) { return ret_f32(e, fn(bits_to_f32(A0))); }
#define H_F2F(fn) static uint32_t h_##fn(emu *e) { return ret_f32(e, fn(bits_to_f32(A0), bits_to_f32(A1))); }
#define H_F1D(fn) static uint32_t h_##fn(emu *e) { return ret_f64(e, fn(arg_f64(e, 0))); }
#define H_F2D(fn) static uint32_t h_##fn(emu *e) { return ret_f64(e, fn(arg_f64(e, 0), arg_f64(e, 2))); }

H_F1F(acosf) H_F1F(asinf) H_F1F(ceilf) H_F1F(cosf) H_F1F(expf) H_F1F(floorf)
H_F1F(logf) H_F1F(log10f) H_F1F(sinf) H_F1F(sqrtf) H_F1F(tanf) H_F1F(fabsf)
H_F2F(atan2f) H_F2F(fmodf) H_F2F(powf)
H_F1D(acos) H_F1D(asin) H_F1D(ceil) H_F1D(cos) H_F1D(exp) H_F1D(floor)
H_F1D(log) H_F1D(log10) H_F1D(sin) H_F1D(sqrt) H_F1D(tan) H_F1D(fabs)
H_F2D(atan2) H_F2D(fmod) H_F2D(pow)

static uint32_t h_isfinitef(emu *e) { return isfinite(bits_to_f32(A0)) ? 1 : 0; }

static uint32_t h_frexp(emu *e) {
    int exp = 0;
    double r = frexp(arg_f64(e, 0), &exp);
    *(int *)(uintptr_t)A2 = exp;
    return ret_f64(e, r);
}

static uint32_t h_modff(emu *e) {
    float ip = 0;
    float r = modff(bits_to_f32(A0), &ip);
    if (A1) *(float *)(uintptr_t)A1 = ip;
    return ret_f32(e, r);
}

// ---------------------------------------------------------------------------
// time
// ---------------------------------------------------------------------------

static uint32_t h_time(emu *e) {
    time_t t = time(0);
    if (A0) *(uint32_t *)(uintptr_t)A0 = (uint32_t)t;
    return (uint32_t)t;
}

static uint32_t h_clock(emu *e) {
    (void)e;
    return (uint32_t)(clock() / (CLOCKS_PER_SEC / 1000));
}

// Round 134, same ABI audit as nanosleep: both take an OUTPUT POINTER (r1 for
// clock_gettime, r0 for gettimeofday) and both wrote it unconditionally. The
// shapes were already right - the guest's 32-bit timespec/timeval is two words -
// but a null or non-guest pointer was a wild host write instead of the EFAULT the
// real thing returns (gettimeofday(NULL) must simply succeed without writing).
static uint32_t h_clock_gettime(emu *e) {
    struct timespec ts;
    if (clock_gettime(I0, &ts)) return (uint32_t)-1;
    if (!A1 || !guest_range_ok(A1, 8)) {
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    emu_copylog("clock_gettime", A1, 0, 8);
    *(uint32_t *)(uintptr_t)A1 = (uint32_t)ts.tv_sec;
    *(uint32_t *)(uintptr_t)(A1 + 4) = (uint32_t)ts.tv_nsec;
    return 0;
}

static uint32_t h_gettimeofday(emu *e) {
    struct timeval tv;
    if (gettimeofday(&tv, 0)) return (uint32_t)-1;
    if (!A0) return 0;              // gettimeofday(NULL, NULL) is legal and writes nothing
    if (!guest_range_ok(A0, 8)) {
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    emu_copylog("gettimeofday", A0, 0, 8);
    *(uint32_t *)(uintptr_t)A0 = (uint32_t)tv.tv_sec;
    *(uint32_t *)(uintptr_t)(A0 + 4) = (uint32_t)tv.tv_usec;
    return 0;
}

// ---------------------------------------------------------------------------
// time: the guest's struct tm (round 134)
//
// `localtime` and `mktime` were not implemented at all, and an unimplemented
// import returns 0 - which is exactly the NULL a caller then dereferences as
// `struct tm *`. That is the cpu error this round caught: at 12:19:54.024 the
// last two host calls before the fault were `mktime(0xbc1ff5b4)` and
// `localtime(0xbc1ff584)`, then `unmapped read at 0 (size 4)`. The thread that
// died (cpu 33, the load's inflate worker) never ran again - host calls frozen at
// 208,762 - and the scene load stopped with it.
//
// bionic's arm struct tm is 44 bytes: nine ints, a 32-bit long tm_gmtoff at 36 and
// a 32-bit tm_zone at 40. The host's is 56 (8-byte long and pointer), so the
// fields are translated one by one and never memcpy'd.
#define GT_TM_SIZE 44

static void guest_tm_to_host(uint32_t ga, struct tm *t) {
    memset(t, 0, sizeof *t);
    t->tm_sec   = (int)(int32_t)u32_at(ga + 0);
    t->tm_min   = (int)(int32_t)u32_at(ga + 4);
    t->tm_hour  = (int)(int32_t)u32_at(ga + 8);
    t->tm_mday  = (int)(int32_t)u32_at(ga + 12);
    t->tm_mon   = (int)(int32_t)u32_at(ga + 16);
    t->tm_year  = (int)(int32_t)u32_at(ga + 20);
    t->tm_wday  = (int)(int32_t)u32_at(ga + 24);
    t->tm_yday  = (int)(int32_t)u32_at(ga + 28);
    t->tm_isdst = (int)(int32_t)u32_at(ga + 32);
}

static void host_tm_to_guest(uint32_t ga, const struct tm *t) {
    uint32_t v;
    v = (uint32_t)(int32_t)t->tm_sec;   memcpy((void *)(uintptr_t)(ga + 0), &v, 4);
    v = (uint32_t)(int32_t)t->tm_min;   memcpy((void *)(uintptr_t)(ga + 4), &v, 4);
    v = (uint32_t)(int32_t)t->tm_hour;  memcpy((void *)(uintptr_t)(ga + 8), &v, 4);
    v = (uint32_t)(int32_t)t->tm_mday;  memcpy((void *)(uintptr_t)(ga + 12), &v, 4);
    v = (uint32_t)(int32_t)t->tm_mon;   memcpy((void *)(uintptr_t)(ga + 16), &v, 4);
    v = (uint32_t)(int32_t)t->tm_year;  memcpy((void *)(uintptr_t)(ga + 20), &v, 4);
    v = (uint32_t)(int32_t)t->tm_wday;  memcpy((void *)(uintptr_t)(ga + 24), &v, 4);
    v = (uint32_t)(int32_t)t->tm_yday;  memcpy((void *)(uintptr_t)(ga + 28), &v, 4);
    v = (uint32_t)(int32_t)t->tm_isdst; memcpy((void *)(uintptr_t)(ga + 32), &v, 4);
    v = (uint32_t)(int32_t)t->tm_gmtoff;
    memcpy((void *)(uintptr_t)(ga + 36), &v, 4);
}

// localtime/gmtime return a pointer to static storage, so one arena buffer per
// function is the right shape: successive calls overwrite it, like the real one.
static uint32_t tm_guest_out(emu *e, int which) {
    static uint32_t slot[2];
    if (!slot[which]) slot[which] = emu_alloc(e, GT_TM_SIZE);
    return slot[which];
}

static uint32_t h_localtime(emu *e) {
    time_t t;
    if (A0) {
        if (!guest_range_ok(A0, 4)) return 0;
        t = (time_t)(int32_t)u32_at(A0);
    } else {
        t = time(0);
    }
    struct tm h;
    if (!localtime_r(&t, &h)) return 0;
    uint32_t g = tm_guest_out(e, 0);
    if (!g) return 0;
    host_tm_to_guest(g, &h);
    return g;
}

static uint32_t h_mktime(emu *e) {
    if (!A0 || !guest_range_ok(A0, GT_TM_SIZE)) {
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    struct tm h;
    guest_tm_to_host(A0, &h);
    time_t r = mktime(&h);
    if (r == (time_t)-1) {
        guest_errno_from_host();
        return (uint32_t)-1;
    }
    // mktime normalises the caller's struct (wday/yday/isdst included); the guest
    // reads those fields back, so they are written out again.
    host_tm_to_guest(A0, &h);
    return (uint32_t)r;
}

// strftime is imported by libunity and libmono (not called yet in this game). It
// takes a guest struct tm, so it is translated here for the same reason.
static uint32_t h_strftime(emu *e) {
    if (!A0 || !A1 || !guest_str_ok(A2) || !A3 || !guest_range_ok(A3, GT_TM_SIZE))
        return 0;
    char buf[1024];
    struct tm h;
    guest_tm_to_host(A3, &h);
    size_t r = strftime(buf, sizeof buf, C2, &h);
    if (r == 0) return 0;
    if (r >= (size_t)A1) return 0;          // POSIX: 0 when the result does not fit
    if (!guest_range_ok(A0, (uint32_t)r + 1)) return 0;
    memcpy((void *)(uintptr_t)A0, buf, r + 1);
    return (uint32_t)r;
}

// clock_getres: same family as clock_gettime (output pointer in r1), and it was
// one of the unimplemented imports this run called at startup.
static uint32_t h_clock_getres(emu *e) {
    struct timespec ts;
    if (clock_getres(I0, &ts)) return (uint32_t)-1;
    if (!A1) return 0;                      // res == NULL is legal
    if (!guest_range_ok(A1, 8)) {
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    *(uint32_t *)(uintptr_t)A1 = (uint32_t)ts.tv_sec;
    *(uint32_t *)(uintptr_t)(A1 + 4) = (uint32_t)ts.tv_nsec;
    return 0;
}

// Round 134: the nanosleep census, so the fix is measurable rather than assumed.
// calls/req_ns say what the guest asked for, slept_ns what this handler actually
// slept, clamped counts requests cut by the 1 s ceiling, bad the pointers that
// were not guest memory, eintr the waits a pending guest signal ended, rem_w the
// interrupted waits that wrote the `rem` out-parameter back.
static uint64_t ns_calls_, ns_req_ns_, ns_slept_ns_, ns_clamped_, ns_bad_,
                ns_eintr_, ns_rem_w_;
void hostlibc_nanosleep_stats(uint64_t *v) {
    if (!v) return;
    v[0] = ns_calls_;
    v[1] = ns_req_ns_;
    v[2] = ns_slept_ns_;
    v[3] = ns_clamped_;
    v[4] = ns_bad_;
    v[5] = ns_eintr_;
    v[6] = ns_rem_w_;
}

static uint32_t h_nanosleep(emu *e) {
    // Returning immediately turned Mono's GC stop-the-world wait into a spin:
    // 7.3 million nanosleep calls and 26 million translated blocks in four
    // seconds. The request is honoured now (clamped, so a bogus huge value cannot
    // park a guest thread for ever), in 20 ms slices that deliver pending guest
    // signals (round 118).
    //
    // Round 134: bionic's signature is
    //     int nanosleep(const struct timespec *req, struct timespec *rem);
    // so r0 is a POINTER. Through round 133 this handler read r0/r1 themselves as
    // tv_sec/tv_nsec, and round 133's probe showed the damage exactly:
    //   nanosleep ABI probe: req=0xb83ffe80 rem=0 -> guest timespec {0 s, 9999000
    //   ns} | by-value A0=-1203765632 A1=0
    // The pointer was a negative tv_sec (clamped to 0) and tv_nsec 0, so every
    // sleep returned at once: Unity's Sleep(0.01) slept nothing, the player loop
    // idle-ticked at ~2.1 kHz instead of 100 Hz and kept the single global
    // execution lock away from the asset loader. The request is now read through
    // the guest pointer, validated with guest_range_ok, and `rem` (when the guest
    // supplies one and the wait is interrupted) gets the time that was left.
    uint32_t reqp = A0, remp = A1;
    int32_t sec = 0, nsec = 0;
    ns_calls_++;
    if (!reqp || !guest_range_ok(reqp, 8)) {
        // A null or non-guest request can never be honoured. The old handler slept
        // 0 for it and returned 0; EFAULT is what the real thing does, and a
        // pointer that is not guest memory is a guest bug worth seeing.
        ns_bad_++;
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    memcpy(&sec, (const void *)(uintptr_t)reqp, 4);
    memcpy(&nsec, (const void *)(uintptr_t)(reqp + 4), 4);
    if (sec < 0 || nsec < 0 || nsec > 999999999L || sec > 1) ns_clamped_++;
    if (sec < 0) sec = 0;
    if (nsec < 0 || nsec > 999999999L) nsec = 0;
    if (sec > 1) sec = 1;
    int64_t left = (int64_t)sec * 1000000000LL + nsec;
    ns_req_ns_ += (uint64_t)left;
    {
        // One-shot confirmation at Unity's Sleep() call site (lr =
        // libunity+0x389ba8): what the guest asked for, read through the pointer.
        static int ns_logged;
        uint32_t ub = module_base_of(e, "libunity.so");
        if (ub && GCPU && GCPU->lr == ub + 0x389ba8u && ns_logged < 4) {
            ns_logged++;
            LOGE("nanosleep: guest req=%#x {%d s, %d ns} -> sleeping %lld us "
                 "(through the pointer now)", reqp, sec, nsec,
                 (long long)(left / 1000));
        }
    }
    emu_exec_suspend();
    blocked_call(GCPU);
    int interrupted = 0;
    int64_t rem_ns = 0;
    int64_t done_ns = 0;
    while (left > 0) {
        int64_t slice = left < BLOCK_SLICE_NS ? left : BLOCK_SLICE_NS;
        struct timespec s, orem;
        s.tv_sec = (time_t)(slice / 1000000000LL);
        s.tv_nsec = (long)(slice % 1000000000LL);
        orem.tv_sec = 0;
        orem.tv_nsec = 0;
        int hr = nanosleep(&s, &orem);
        left -= slice;
        done_ns += slice;
        if (blocked_tick(GCPU)) {
            // The unslept part of the current slice plus every whole slice left.
            rem_ns = left;
            if (hr != 0 && orem.tv_sec >= 0 && orem.tv_nsec >= 0 &&
                orem.tv_nsec < 1000000000L)
                rem_ns += (int64_t)orem.tv_sec * 1000000000LL + orem.tv_nsec;
            if (rem_ns > left + slice) rem_ns = left + slice;
            interrupted = 1;
            break;
        }
    }
    emu_exec_resume();
    ns_slept_ns_ += (uint64_t)(done_ns - (interrupted ? rem_ns : 0));
    if (interrupted) {
        ns_eintr_++;
        // bionic writes the time that was left into *rem on EINTR. The guest's
        // timespec is the 32-bit one: two 32-bit words.
        if (remp && guest_range_ok(remp, 8)) {
            uint32_t rs = (uint32_t)(rem_ns / 1000000000LL);
            uint32_t rn = (uint32_t)(rem_ns % 1000000000LL);
            memcpy((void *)(uintptr_t)remp, &rs, 4);
            memcpy((void *)(uintptr_t)(remp + 4), &rn, 4);
            ns_rem_w_++;
        }
        guest_set_errno(EINTR);
        return (uint32_t)-1;
    }
    return 0;
}
static uint32_t h_usleep(emu *e) {
    useconds_t us = (useconds_t)A0;
    if (us > 1000000u) us = 1000000u;
    emu_exec_suspend();
    usleep(us);
    emu_exec_resume();
    return 0;
}
static uint32_t h_sched_yield(emu *e) { (void)e; return 0; }
static uint32_t h_setpriority(emu *e) { (void)e; return 0; }
static uint32_t h_getpriority(emu *e) { (void)e; return 20; }

// ---------------------------------------------------------------------------
// threads
//
// A guest thread is a real host thread with its own uc_engine and register
// file; the arena is shared, so guest memory needs no synchronisation beyond
// what the guest itself does. pthread keys are per thread, like the real thing.
// ---------------------------------------------------------------------------

#define MAX_KEYS 64
// (round 121: the values live in emu_cpu.tls_values, one array per guest thread)

// bionic's synchronisation objects are 4-byte futex words. The real object
// lives on the host side, keyed by the address the guest allocated.
//
// Round 117: these were fixed arrays of 256 slots. When the mutex table filled,
// pthread_mutex_init returned ENOMEM, Mono's critical-section assert fired and
// 97 SIGSEGVs were swallowed. They are now growable chained hashes keyed by the
// guest address: the slot count follows the number of *live* objects (destroy
// destroys the host object and returns the slot to a free list), so the table
// cannot run out and a long run cannot leak host mutexes either.
#define SYNC_KIND_MUTEX 0
#define SYNC_KIND_COND  1
#define SYNC_KIND_SEM   2
#define SYNC_KINDS      3

typedef struct sync_obj {
    pthread_mutex_t m;
    pthread_cond_t c;
    sem_t s;
    // Round 148: the mutex a guest condition variable waits under, and the signal
    // generation counter. A wait may not be handed to the host's
    // pthread_cond_timedwait with the *guest* mutex: that call releases it and, when
    // the wait ends, re-acquires it - and the re-acquire blocks inside libc, where
    // this runtime can neither reach a block boundary nor run a pending suspend
    // handler. That is exactly where the round-148 stop-the-world cycle closed:
    // three threads parked inside pthread_cond_wait could not acknowledge SIGPWR
    // because the mutex they had to re-take was held by a thread already suspended.
    // So the wait happens on this gate (which no guest code ever holds) and the guest
    // mutex is taken back through a 20 ms sliced acquire that delivers pending signals
    // in place (mutex_lock_sliced).
    pthread_mutex_t gate;
    uint32_t cseq;   // bumped by signal/broadcast, read by the waiter under `gate`
    // Round 133: the census lives on the heap object, not on the table slot. The
    // slot array reallocs whenever a new guest synchronisation object is created,
    // and a thread parked in sem_wait keeps its `sl` across the wait: its
    // `sl->nblocked++` after each 20 ms timeout then landed in the freed old
    // array. The counters in this capture froze at exactly the moment the asset
    // loader created a batch of semaphores, which is the fingerprint of that
    // write-into-freed-memory. `o` is heap-allocated and never moves, so a
    // waiter's writes after a blocked wait stay valid.
    uint64_t nwait, nblocked, npost, ntry, ndestroy;
    uint32_t init_pc, init_lr, wait_lr, post_lr;
    // Round 140: the condvar census. The frame thread parks in pthread_cond_wait
    // and nothing wakes it, so a condvar needs the same evidence a semaphore got
    // in round 133: how many waits, how many wake-ups really arrived, how many
    // signals/broadcasts were delivered while nobody was waiting (a lost wake-up
    // is invisible without that split), and the guest call sites.
    uint64_t nsignal, nbcast, nlost, nwake, ntimeout;
    uint32_t sig_lr, bcast_lr, wait_mutex;
    // Round 133: who is blocked here right now (waiting-cpu in the dump). A
    // semaphore is waited on by one thread in this game, so the first waiter is
    // recorded and cleared when the last one leaves.
    int waiters;
    uint32_t wait_cpu, wait_tid;
    int64_t wait_since_ms;
    int orphan;   // destroyed while waiters > 0: freed by the last waiter
    // Round 144: who holds a guest mutex. The frame thread is blocked in
    // std::mutex::lock (libunity+0x10680c) at the round-144 stall and the thread
    // dump could only say "somebody else holds it"; a thread that spins or dies
    // while holding one is otherwise invisible. Recorded on the stable object, so
    // it survives the slot array realloc.
    uint32_t owner_cpu, owner_tid;
    int owner_depth;
};

typedef struct {
    uint32_t addr;
    int next;   // next slot index in the bucket chain, -1 = end
    int used;
    sync_obj *o;   // stable heap pointer: the slot array itself may realloc
} sync_slot;

typedef struct {
    const char *name;
    int kind;
    sync_slot *slots;
    int cap;        // slot-array capacity
    int hwm;        // slots ever used (for the reuse counter)
    int used;       // live objects
    int *hash;      // bucket heads (-1), hcap entries (power of two)
    int hcap;
    uint64_t nnew, ndestroy, nreuse, nfail;
} sync_table;

static sync_table g_sync[SYNC_KINDS] = {
    {.name = "mutex", .kind = SYNC_KIND_MUTEX},
    {.name = "cond", .kind = SYNC_KIND_COND},
    {.name = "sem", .kind = SYNC_KIND_SEM},
};

static int sync_rehash(sync_table *t, int hcap) {
    int *h = (int *)malloc((size_t)hcap * sizeof *h);
    if (!h) return -1;
    for (int i = 0; i < hcap; i++) h[i] = -1;
    for (int i = 0; i < t->cap; i++) {
        if (!t->slots[i].used) continue;
        unsigned b = (unsigned)((t->slots[i].addr >> 2) & (unsigned)(hcap - 1));
        t->slots[i].next = h[b];
        h[b] = i;
    }
    free(t->hash);
    t->hash = h;
    t->hcap = hcap;
    return 0;
}

// 0 = allocation failure (logged once per table and counted); the guest then
// gets ENOMEM. A full table can no longer happen: slots grow and are recycled.
static sync_slot *sync_slot_get(sync_table *t, emu *e, uint32_t addr, int create) {
    emu_heap_lock(e);
    if (!t->hcap && sync_rehash(t, 256) != 0) {
        t->nfail++;
        if (t->nfail == 1)
            LOGE("sync: %s: cannot allocate the hash; the guest gets ENOMEM",
                 t->name);
        emu_heap_unlock(e);
        return 0;
    }
    unsigned b = (unsigned)((addr >> 2) & (unsigned)(t->hcap - 1));
    for (int i = t->hash[b]; i >= 0; i = t->slots[i].next)
        if (t->slots[i].used && t->slots[i].addr == addr) {
            emu_heap_unlock(e);
            return &t->slots[i];
        }
    if (!create) {
        emu_heap_unlock(e);
        return 0;
    }
    int idx = -1;
    for (int i = 0; i < t->cap; i++)
        if (!t->slots[i].used) {
            idx = i;
            break;
        }
    if (idx >= 0) {
        if (idx < t->hwm) t->nreuse++;
        else t->hwm = idx + 1;
    } else {
        int oldcap = t->cap;
        int cap = oldcap ? oldcap * 2 : 32;
        sync_slot *s = (sync_slot *)realloc(t->slots, (size_t)cap * sizeof *s);
        if (!s) {
            t->nfail++;
            if (t->nfail == 1)
                LOGE("sync: %s: cannot grow to %d slots; the guest gets ENOMEM",
                     t->name, cap);
            emu_heap_unlock(e);
            return 0;
        }
        for (int i = oldcap; i < cap; i++) {
            s[i].used = 0;
            s[i].next = -1;
            s[i].addr = 0;
            s[i].o = 0;
        }
        t->slots = s;
        t->cap = cap;
        idx = oldcap;
    }
    // The object is heap-allocated, not embedded in the slot array: a waiter may
    // hold &slot->o->m across a pthread_cond_wait while another thread creates a
    // new object and reallocs the slot array (the first dynamic build lost a
    // wakeup exactly that way and stalled in the asset loader).
    sync_obj *o = (sync_obj *)calloc(1, sizeof *o);
    if (!o) {
        t->nfail++;
        if (t->nfail == 1)
            LOGE("sync: %s: cannot allocate an object; the guest gets ENOMEM",
                 t->name);
        emu_heap_unlock(e);
        return 0;
    }
    sync_slot *sl = &t->slots[idx];
    sl->used = 1;
    sl->addr = addr;
    sl->o = o;
    // Round 119/133: the census starts at zero on the object (calloc already
    // zeroes it, but a recycled slot must never inherit stale numbers).
    o->nwait = o->nblocked = o->npost = o->ntry = o->ndestroy = 0;
    o->init_pc = o->init_lr = o->wait_lr = o->post_lr = 0;
    o->nsignal = o->nbcast = o->nlost = o->nwake = o->ntimeout = 0;
    o->sig_lr = o->bcast_lr = o->wait_mutex = 0;
    o->waiters = 0;
    o->wait_cpu = 0xffffffffu;
    o->wait_tid = 0;
    o->wait_since_ms = 0;
    o->orphan = 0;
    // Round 144: the holder census. 0xffffffff means "nobody holds it".
    o->owner_cpu = 0xffffffffu;
    o->owner_tid = 0;
    o->owner_depth = 0;
    // Round 148: every object gets the condvar gate (cheap, and it keeps the free
    // path from having to know which kind was initialised).
    pthread_mutex_init(&o->gate, 0);
    o->cseq = 0;
    if (t->kind == SYNC_KIND_MUTEX) {
        // Guest mutexes are made recursive unconditionally: the guest may ask
        // for PTHREAD_MUTEX_RECURSIVE through pthread_mutexattr_settype, and a
        // non-recursive host mutex deadlocks the moment the same thread locks
        // twice. Recursive behaves identically for ordinary use.
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&o->m, &attr);
        pthread_mutexattr_destroy(&attr);
    } else if (t->kind == SYNC_KIND_COND) {
        pthread_condattr_t ca;
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&o->c, &ca);
        pthread_condattr_destroy(&ca);
    }
    // SEM: h_sem_init() initialises the host semaphore once the slot exists.
    sl->next = t->hash[b];
    t->hash[b] = idx;
    t->used++;
    t->nnew++;
    if (t->used > t->hcap * 2 && sync_rehash(t, t->hcap * 2) != 0) t->nfail++;
    emu_heap_unlock(e);
    return sl;
}

static sync_obj *sync_get(sync_table *t, emu *e, uint32_t addr, int create) {
    sync_slot *s = sync_slot_get(t, e, addr, create);
    return s ? s->o : 0;
}

static sync_slot *sync_sem_slot(emu *e, uint32_t addr, int create) {
    return sync_slot_get(&g_sync[SYNC_KIND_SEM], e, addr, create);
}

static pthread_mutex_t *sync_mutex(emu *e, uint32_t addr, int create) {
    sync_obj *o = sync_get(&g_sync[SYNC_KIND_MUTEX], e, addr, create);
    return o ? &o->m : 0;
}

// Round 144: the census object of a guest mutex, for the holder/wait census.
static sync_obj *sync_mutex_obj(emu *e, uint32_t addr, int create) {
    return sync_get(&g_sync[SYNC_KIND_MUTEX], e, addr, create);
}

static sync_obj *sync_cond_obj(emu *e, uint32_t addr, int create) {
    return sync_get(&g_sync[SYNC_KIND_COND], e, addr, create);
}

static pthread_cond_t *sync_cond(emu *e, uint32_t addr, int create) {
    sync_obj *o = sync_cond_obj(e, addr, create);
    return o ? &o->c : 0;
}

// --- round 148: acquires and waits a stop-the-world can interrupt ------------
// Both helpers exist for the same reason: a thread blocked in a host call has no
// block boundary, so a suspend signal for it can only be acknowledged from inside
// the wait. A real kernel interrupts the thread wherever it is, runs the handler
// and leaves the thread suspended there; emu_deliver_pending_here() gives us the
// same shape (handler on a temporary CPU carrying this thread's context), and these
// two loops are the places that have to call it: the guest-mutex acquire, and the
// mutex re-acquire after a condition wait.
static int mutex_lock_sliced(emu *e, pthread_mutex_t *m, const char *why) {
    if (pthread_mutex_trylock(m) == 0) return 0;
    int slices = 0;
    for (;;) {
        emu_deliver_pending_here(e);   // handler runs here, on this thread
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += BLOCK_SLICE_MS / 1000;
        ts.tv_nsec += (long)(BLOCK_SLICE_MS % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        int r = pthread_mutex_timedlock(m, &ts);
        if (r == 0) return 0;
        if (r != ETIMEDOUT) return r;
        slices++;
        if (slices == 50 || (slices % 250) == 0) {
            // 1 s, then every 5 s: a lock held across a suspension is normal (the
            // holder is stopped by the collector) but it must not be invisible.
            LOGE("mutex acquire (%s): still waiting for %p after %d slices "
                 "(thread %u tid=%u)", why ? why : "?", (void *)m, slices,
                 GCPU ? GCPU->id : 0, GCPU ? GCPU->guest_tid : 0);
        }
    }
}

// One 20 ms slice of a condition wait: release the guest mutex (the caller holds
// it), wait on the condition under the object's gate, then take the mutex back
// through the interruptible acquire. Returns 0 when signalled, ETIMEDOUT on the
// deadline, or another errno.
static int cond_wait_once(emu *e, sync_obj *o, pthread_mutex_t *m,
                          const struct timespec *ts) {
    int r = 0;
    pthread_mutex_lock(&o->gate);
    uint32_t seq0 = o->cseq;
    pthread_mutex_unlock(m);
    while (o->cseq == seq0) {
        if (pthread_cond_timedwait(&o->c, &o->gate, ts) != 0) {
            r = ETIMEDOUT;
            break;
        }
    }
    pthread_mutex_unlock(&o->gate);
    int lr = mutex_lock_sliced(e, m, "cond wait re-acquire");
    if (lr != 0) return lr;
    return r;
}

static sem_t *sync_sem(emu *e, uint32_t addr, int create) {
    sync_obj *o = sync_get(&g_sync[SYNC_KIND_SEM], e, addr, create);
    return o ? &o->s : 0;
}

// Round 117: synchronisation table occupancy and lifetime counters for the dump.
// v[] = mutex used/cap, cond used/cap, sem used/cap, then total new / destroy /
// reuse / allocation-failure counts.
void hostlibc_sync_stats(uint64_t *v) {
    if (!v) return;
    uint64_t nnew = 0, ndestroy = 0, nreuse = 0, nfail = 0;
    for (int k = 0; k < SYNC_KINDS; k++) {
        v[k * 2] = (uint64_t)g_sync[k].used;
        v[k * 2 + 1] = (uint64_t)g_sync[k].cap;
        nnew += g_sync[k].nnew;
        ndestroy += g_sync[k].ndestroy;
        nreuse += g_sync[k].nreuse;
        nfail += g_sync[k].nfail;
    }
    v[6] = nnew;
    v[7] = ndestroy;
    v[8] = nreuse;
    v[9] = nfail;
}

// Round 119: per-semaphore census, sorted by sem_wait count (descending). The
// semaphore with many waits and no posts is the one whose poster is missing; the
// init/wait/post lr values name the guest call sites.
//
// Round 133: the numbers come from the stable object, not the table slot, and the
// line now carries the live semaphore value and the identity of the blocked
// waiter (`waiting-cpu`), so "who waits on this one" no longer has to be inferred.
typedef struct {
    uint32_t addr, init_pc, init_lr, wait_lr, post_lr;
    uint32_t wait_cpu, wait_tid;
    uint64_t nwait, nblocked, npost, ntry;
    int waiters, value;
    int64_t age_ms;
} sem_census_line;

void hostlibc_sem_census(emu *e) {
    enum { CENSUS_MAX = 256 };
    static sem_census_line c[CENSUS_MAX];
    int n = 0;
    sync_table *t = &g_sync[SYNC_KIND_SEM];
    emu_heap_lock(e);
    int64_t now = host_now_ns() / 1000000;
    for (int i = 0; i < t->cap && n < CENSUS_MAX; i++) {
        sync_obj *o = t->slots[i].o;
        if (!t->slots[i].used || !o) continue;
        c[n].addr = t->slots[i].addr;
        c[n].init_pc = o->init_pc;
        c[n].init_lr = o->init_lr;
        c[n].wait_lr = o->wait_lr;
        c[n].post_lr = o->post_lr;
        c[n].nwait = o->nwait;
        c[n].nblocked = o->nblocked;
        c[n].npost = o->npost;
        c[n].ntry = o->ntry;
        c[n].waiters = o->waiters;
        c[n].wait_cpu = o->wait_cpu;
        c[n].wait_tid = o->wait_tid;
        c[n].age_ms = o->waiters ? now - o->wait_since_ms : 0;
        c[n].value = -1;
        sem_getvalue(&o->s, &c[n].value);
        n++;
    }
    emu_heap_unlock(e);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && c[j - 1].nwait < c[j].nwait; j--) {
            sem_census_line tmp = c[j];
            c[j] = c[j - 1];
            c[j - 1] = tmp;
        }
    for (int i = 0; i < n; i++) {
        char b1[96], b2[96], b3[96], b4[96];
        const char *init = c[i].init_lr
                               ? describe_addr(e, c[i].init_lr, b2, sizeof b2)
                               : "none";
        const char *wait = c[i].wait_lr
                               ? describe_addr(e, c[i].wait_lr, b3, sizeof b3)
                               : "none";
        const char *post = c[i].post_lr
                               ? describe_addr(e, c[i].post_lr, b4, sizeof b4)
                               : "none";
        char wb[64];
        if (c[i].waiters)
            snprintf(wb, sizeof wb, "waiting-cpu=%u tid=%u age=%lldms waiters=%d",
                     c[i].wait_cpu, c[i].wait_tid, (long long)c[i].age_ms,
                     c[i].waiters);
        else
            snprintf(wb, sizeof wb, "waiting-cpu=- waiters=0");
        LOGE("sem[%d] %#x [%s] waits=%llu blocked=%llu posts=%llu try=%llu "
             "value=%d %s init=%s wait=%s post=%s",
             i, c[i].addr, describe_addr(e, c[i].addr, b1, sizeof b1),
             (unsigned long long)c[i].nwait, (unsigned long long)c[i].nblocked,
             (unsigned long long)c[i].npost, (unsigned long long)c[i].ntry,
             c[i].value, wb, init, wait, post);
    }
}

// ---------------------------------------------------------------------------
// Round 144: guest mutexes that are held or waited for, with the holder named
// ---------------------------------------------------------------------------
// The semaphore census names which CPU waits on the GfxDevice command semaphore;
// the other half of the round-144 stall is a *mutex*: the frame thread (cpu 2)
// sits in std::mutex::lock (libunity+0x10680c -> the wrapper at libunity+0x389c78
// -> pthread_mutex_lock) while twenty other threads wait on sems. Until this
// census the dump could only say "somebody else holds it". A mutex is listed when
// it has a waiter or a recorded holder, so the output stays short.
void hostlibc_mutex_census(emu *e) {
    enum { MUTEX_MAX = 96 };
    typedef struct {
        uint32_t addr, wait_cpu, wait_tid, wait_lr, owner_cpu, owner_tid;
        uint64_t nwait;
        int waiters, owner_depth;
        int64_t age_ms;
    } mutex_line;
    static mutex_line c[MUTEX_MAX];
    int n = 0;
    sync_table *t = &g_sync[SYNC_KIND_MUTEX];
    emu_heap_lock(e);
    int64_t now = host_now_ns() / 1000000;
    for (int i = 0; i < t->cap && n < MUTEX_MAX; i++) {
        sync_obj *o = t->slots[i].o;
        if (!t->slots[i].used || !o) continue;
        if (!o->waiters && (o->owner_depth == 0 || o->owner_cpu == 0xffffffffu))
            continue;
        c[n].addr = t->slots[i].addr;
        c[n].nwait = o->nwait;
        c[n].waiters = o->waiters;
        c[n].wait_cpu = o->wait_cpu;
        c[n].wait_tid = o->wait_tid;
        c[n].wait_lr = o->wait_lr;
        c[n].owner_cpu = o->owner_cpu;
        c[n].owner_tid = o->owner_tid;
        c[n].owner_depth = o->owner_depth;
        c[n].age_ms = o->waiters ? now - o->wait_since_ms : 0;
        n++;
    }
    emu_heap_unlock(e);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && c[j - 1].nwait < c[j].nwait; j--) {
            mutex_line tmp = c[j];
            c[j] = c[j - 1];
            c[j - 1] = tmp;
        }
    for (int i = 0; i < n && i < 12; i++) {
        char b1[96], b2[96];
        const char *where = c[i].wait_lr
                                ? describe_addr(e, c[i].wait_lr, b2, sizeof b2)
                                : "none";
        LOGE("mutex[%d] %#x [%s] waits=%llu waiters=%d waiting-cpu=%u tid=%u "
             "age=%lldms wait=%s | owner-cpu=%u tid=%u depth=%d",
             i, c[i].addr, describe_addr(e, c[i].addr, b1, sizeof b1),
             (unsigned long long)c[i].nwait, c[i].waiters, c[i].wait_cpu,
             c[i].wait_tid, (long long)c[i].age_ms, where, c[i].owner_cpu,
             c[i].owner_tid, c[i].owner_depth);
    }
}

// ---------------------------------------------------------------------------
// Round 133: semaphore event ring
//
// The census says "posts=0" but not whether a post ever arrived while nobody was
// waiting, nor which event came last before a thread blocked. The ring keeps the
// last 64 wait/post/trywait events (newest last) with the semaphore address, the
// CPU and guest tid, and the guest call site (lr), which is the return address
// after the sem_* call, so it points one instruction past the call like every
// other site in this dump. A post while nobody waits still shows `value=1`
// afterwards: sem_t is a counting semaphore, not a flag, and this is how the
// capture proves it for the semaphore in question.
//
// `W` = sem_wait entered (value= before waiting), `R` = sem_wait returned,
// `P` = sem_post returned (value= after), `T` = sem_trywait.
// `blocked=1` on W/R means that wait timed out at least once (it really blocked).
// ---------------------------------------------------------------------------
#define SEM_EV_MAX 64
static uint32_t u32_at(uint32_t a);   // defined below with the Mono probes
typedef struct {
    uint64_t seq;
    uint32_t addr, cpu, tid, lr;
    int32_t value;
    uint32_t kind;     // 0 W, 1 R, 2 P, 3 T
    uint32_t blocked;
    int32_t ret;
} sem_ev;

static sem_ev g_sem_ev[SEM_EV_MAX];
static uint64_t g_sem_ev_seq;
static volatile int g_sem_ev_spin;

static void sem_ev_lock(void) {
    while (__sync_lock_test_and_set(&g_sem_ev_spin, 1)) {
        // A few hundred ns at worst: another thread is appending one event.
        struct timespec ts = {0, 1000};
        nanosleep(&ts, 0);
    }
}
static void sem_ev_unlock(void) { __sync_lock_release(&g_sem_ev_spin); }

// Returns the new event's sequence number so a wait can mark it "blocked" later.
static uint64_t sem_ev_push(uint32_t kind, uint32_t addr, int blocked, int32_t value,
                            int32_t ret) {
    emu_cpu *c = GCPU;
    sem_ev_lock();
    uint64_t seq = g_sem_ev_seq++;
    sem_ev *ev = &g_sem_ev[seq & (SEM_EV_MAX - 1)];
    ev->seq = seq;
    ev->addr = addr;
    ev->cpu = c ? c->id : 0;
    ev->tid = c ? c->guest_tid : 0;
    ev->lr = c ? c->lr : 0;
    ev->value = value;
    ev->kind = kind;
    ev->blocked = (uint32_t)blocked;
    ev->ret = ret;
    sem_ev_unlock();
    return seq;
}

// Called from the 4 s dump: newest last, so the last line is the event closest to
// the moment the waiter stopped.
void hostlibc_sem_events(emu *e) {
    sem_ev copy[SEM_EV_MAX];
    uint64_t seq;
    sem_ev_lock();
    seq = g_sem_ev_seq;
    memcpy(copy, g_sem_ev, sizeof copy);
    sem_ev_unlock();
    int have = seq < SEM_EV_MAX ? (int)seq : SEM_EV_MAX;
    LOGE("sem events: %d of %llu kept (newest last); W=wait enter R=wait return "
         "P=post T=trywait", have, (unsigned long long)seq);
    for (int i = have; i > 0; i--) {
        sem_ev *ev = &copy[(seq - (uint64_t)i) & (SEM_EV_MAX - 1)];
        if (ev->seq != seq - (uint64_t)i) continue;   // overwritten mid-copy
        static const char kn[4] = {'W', 'R', 'P', 'T'};
        char b[96];
        char vb[32];
        if (ev->value < 0) snprintf(vb, sizeof vb, "value=?");
        else snprintf(vb, sizeof vb, "value=%d", ev->value);
        LOGE("  semev #%llu %c addr=%#x cpu=%u tid=%u lr=%s %s blocked=%u ret=%d",
             (unsigned long long)ev->seq, kn[ev->kind & 3], ev->addr, ev->cpu,
             ev->tid, describe_addr(e, ev->lr, b, sizeof b), vb, ev->blocked,
             ev->ret);
    }
}

// Round 133: the object around a semaphore a thread is blocked on. The vtable
// pointer (if any) is a libunity .data.rel.ro address and the string family of
// the constructor/destructor names the abstraction. Printed only for semaphores
// with a live waiter, so the dump stays readable.
void hostlibc_sem_context(emu *e) {
    sync_table *t = &g_sync[SYNC_KIND_SEM];
    enum { CTX_MAX = 4, CTX_WORDS = 16 };
    struct ctx {
        uint32_t addr, cpu, waiters;
        int64_t age_ms;
        uint32_t w[CTX_WORDS];
    } out[CTX_MAX];
    int shown = 0;
    emu_heap_lock(e);
    int64_t now = host_now_ns() / 1000000;
    for (int i = 0; i < t->cap && shown < CTX_MAX; i++) {
        sync_obj *o = t->slots[i].o;
        if (!t->slots[i].used || !o || o->waiters == 0) continue;
        out[shown].addr = t->slots[i].addr;
        out[shown].cpu = o->wait_cpu;
        out[shown].age_ms = now - o->wait_since_ms;
        out[shown].waiters = (uint32_t)o->waiters;
        for (int k = 1; k <= CTX_WORDS; k++)
            out[shown].w[k - 1] = u32_at(out[shown].addr - (uint32_t)k * 4);
        shown++;
    }
    emu_heap_unlock(e);
    for (int i = 0; i < shown; i++) {
        char line[1100];
        int off = snprintf(line, sizeof line, "sem ctx %#x waiting-cpu=%u waiters=%u "
                           "age=%lldms:", out[i].addr, out[i].cpu, out[i].waiters,
                           (long long)out[i].age_ms);
        for (int k = 1; k <= CTX_WORDS; k++) {
            uint32_t v = out[i].w[k - 1];
            if (v == 0) {
                off += snprintf(line + off, sizeof line - off, " -%d=0", k * 4);
            } else {
                char ab[96];
                off += snprintf(line + off, sizeof line - off, " -%d=%#x[%s]",
                                k * 4, v, describe_addr(e, v, ab, sizeof ab));
            }
            if (off > (int)sizeof line - 160) break;
        }
        LOGE("%s", line);
    }
}


// ---------------------------------------------------------------------------
// Round 142: condition-variable census, event ring and context.
//
// The frame thread parks in pthread_cond_wait at libunity+0x545390 and no
// wake-up ever arrives (rounds 139-141). Semaphores got exactly this evidence in
// round 133 and it named the missing edge in one round, so a condition variable
// now records the same facts:
//
//   * per object, on the stable heap object: waits, wakes (a real signal), time-
//     outs, signals/broadcasts delivered and how many of those arrived while
//     nobody was waiting (nlost - a lost wake-up is invisible without the
//     split), plus the guest call site (lr) of the wait and of the last signal;
//   * the last 64 events, newest last, with the cond address, cpu, guest tid,
//     lr, the waiter count at that moment, whether a wait really blocked and
//     what it returned;
//   * the words around a cond with a live waiter, so the object it belongs to
//     (and the predicate the guest is looping on) can be named from the log.
//
// `W` wait entered, `R` wait returned, `S` signal, `B` broadcast,
// `T` timedwait entered, `D` destroy while a thread was parked in it.
// ---------------------------------------------------------------------------
#define COND_EV_MAX 64
typedef struct {
    uint64_t seq;
    uint32_t addr, cpu, tid, lr;
    int32_t waiters;
    uint32_t kind;
    uint32_t blocked;
    int32_t ret;
} cond_ev;

static cond_ev g_cond_ev[COND_EV_MAX];
static uint64_t g_cond_ev_seq;
static volatile int g_cond_ev_spin;

static void cond_ev_lock(void) {
    while (__sync_lock_test_and_set(&g_cond_ev_spin, 1)) {
        struct timespec ts = {0, 1000};
        nanosleep(&ts, 0);
    }
}
static void cond_ev_unlock(void) { __sync_lock_release(&g_cond_ev_spin); }

static uint64_t cond_ev_push(uint32_t kind, uint32_t addr, int32_t waiters,
                            int blocked, int32_t ret) {
    emu_cpu *c = GCPU;
    cond_ev_lock();
    uint64_t seq = g_cond_ev_seq++;
    cond_ev *ev = &g_cond_ev[seq & (COND_EV_MAX - 1)];
    ev->seq = seq;
    ev->addr = addr;
    ev->cpu = c ? c->id : 0;
    ev->tid = c ? c->guest_tid : 0;
    ev->lr = c ? c->lr : 0;
    ev->waiters = waiters;
    ev->kind = kind;
    ev->blocked = (uint32_t)blocked;
    ev->ret = ret;
    cond_ev_unlock();
    return seq;
}

// Marks the W event of a wait that really timed out at least once (the ring
// entry is still ours unless 63 other condvar events arrived meanwhile).
static void cond_ev_mark_blocked(uint64_t seq) {
    cond_ev_lock();
    cond_ev *ev = &g_cond_ev[seq & (COND_EV_MAX - 1)];
    if (ev->seq == seq) ev->blocked = 1;
    cond_ev_unlock();
}

// Shared accounting for pthread_cond_timedwait (the pthread_cond_wait handler
// does the same inline). Returns the object so the leave call can still release
// an object that was destroyed while this thread was parked.
static void *cond_note_wait_enter(emu *e, uint32_t addr, uint32_t mutex,
                                  uint32_t kind, uint64_t *seq) {
    sync_obj *o = sync_cond_obj(e, addr, 1);
    if (!o) return 0;
    if (GCPU) o->wait_lr = GCPU->lr;
    o->wait_mutex = mutex;
    o->nwait++;
    emu_heap_lock(e);
    int w = ++o->waiters;
    if (w == 1 && GCPU) {
        o->wait_cpu = GCPU->id;
        o->wait_tid = GCPU->guest_tid;
        o->wait_since_ms = host_now_ns() / 1000000;
    }
    int waiters = o->waiters;
    emu_heap_unlock(e);
    if (seq) *seq = cond_ev_push(kind, addr, waiters, 0, 0);
    return o;
}

static void cond_note_wait_leave(emu *e, void *obj, uint32_t addr, uint64_t seq,
                                 int r, int blocked) {
    (void)seq;
    sync_obj *o = (sync_obj *)obj;
    if (!o) {
        if (blocked) cond_ev_push(1, addr, -1, 1, r);
        return;
    }
    int freeit = 0, left = 0;
    emu_heap_lock(e);
    if (o->waiters > 0) o->waiters--;
    left = o->waiters;
    if (o->waiters == 0) {
        o->wait_cpu = 0xffffffffu;
        o->wait_tid = 0;
        if (o->orphan) freeit = 1;
    }
    emu_heap_unlock(e);
    if (r == 0) o->nwake++;
    else if (r == ETIMEDOUT) o->ntimeout++;
    cond_ev_push(1, addr, left, blocked, r);
    if (freeit) free(o);
}

typedef struct {
    uint32_t addr, init_lr, wait_lr, sig_lr, bcast_lr, wait_mutex;
    uint32_t wait_cpu, wait_tid;
    uint64_t nwait, nblocked, nwake, ntimeout, nsignal, nbcast, nlost;
    int waiters;
    int64_t age_ms;
} cond_census_line;

void hostlibc_cond_census(emu *e) {
    enum { CENSUS_MAX = 256 };
    static cond_census_line c[CENSUS_MAX];
    int n = 0;
    sync_table *t = &g_sync[SYNC_KIND_COND];
    emu_heap_lock(e);
    int64_t now = host_now_ns() / 1000000;
    for (int i = 0; i < t->cap && n < CENSUS_MAX; i++) {
        sync_obj *o = t->slots[i].o;
        if (!t->slots[i].used || !o) continue;
        c[n].addr = t->slots[i].addr;
        c[n].init_lr = o->init_lr;
        c[n].wait_lr = o->wait_lr;
        c[n].sig_lr = o->sig_lr;
        c[n].bcast_lr = o->bcast_lr;
        c[n].wait_mutex = o->wait_mutex;
        c[n].nwait = o->nwait;
        c[n].nblocked = o->nblocked;
        c[n].nwake = o->nwake;
        c[n].ntimeout = o->ntimeout;
        c[n].nsignal = o->nsignal;
        c[n].nbcast = o->nbcast;
        c[n].nlost = o->nlost;
        c[n].waiters = o->waiters;
        c[n].wait_cpu = o->wait_cpu;
        c[n].wait_tid = o->wait_tid;
        c[n].age_ms = o->waiters ? now - o->wait_since_ms : 0;
        n++;
    }
    emu_heap_unlock(e);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && c[j - 1].nwait < c[j].nwait; j--) {
            cond_census_line tmp = c[j];
            c[j] = c[j - 1];
            c[j - 1] = tmp;
        }
    for (int i = 0; i < n; i++) {
        char b1[96], b2[96], b3[96], b4[96];
        const char *init = c[i].init_lr
                               ? describe_addr(e, c[i].init_lr, b2, sizeof b2)
                               : "none";
        const char *wait = c[i].wait_lr
                               ? describe_addr(e, c[i].wait_lr, b3, sizeof b3)
                               : "none";
        const char *sigl = c[i].sig_lr
                               ? describe_addr(e, c[i].sig_lr, b4, sizeof b4)
                               : "none";
        char wb[72];
        if (c[i].waiters)
            snprintf(wb, sizeof wb, "waiting-cpu=%u tid=%u age=%lldms waiters=%d",
                     c[i].wait_cpu, c[i].wait_tid, (long long)c[i].age_ms,
                     c[i].waiters);
        else
            snprintf(wb, sizeof wb, "waiting-cpu=- waiters=0");
        LOGE("cond[%d] %#x [%s] waits=%llu blocked=%llu wakes=%llu timeouts=%llu "
             "signal=%llu bcast=%llu lost=%llu %s mutex=%#x init=%s wait=%s "
             "sig=%s bcast=%s",
             i, c[i].addr, describe_addr(e, c[i].addr, b1, sizeof b1),
             (unsigned long long)c[i].nwait, (unsigned long long)c[i].nblocked,
             (unsigned long long)c[i].nwake, (unsigned long long)c[i].ntimeout,
             (unsigned long long)c[i].nsignal, (unsigned long long)c[i].nbcast,
             (unsigned long long)c[i].nlost, wb, c[i].wait_mutex, init, wait,
             sigl,
             c[i].bcast_lr ? describe_addr(e, c[i].bcast_lr, b4, sizeof b4)
                           : "none");
    }
}

void hostlibc_cond_events(emu *e) {
    cond_ev copy[COND_EV_MAX];
    uint64_t seq;
    cond_ev_lock();
    seq = g_cond_ev_seq;
    memcpy(copy, g_cond_ev, sizeof copy);
    cond_ev_unlock();
    int have = seq < COND_EV_MAX ? (int)seq : COND_EV_MAX;
    LOGE("cond events: %d of %llu kept (newest last); W=wait enter R=wait return "
         "S=signal B=broadcast T=timedwait enter D=destroy-with-waiter",
         have, (unsigned long long)seq);
    for (int i = have; i > 0; i--) {
        cond_ev *ev = &copy[(seq - (uint64_t)i) & (COND_EV_MAX - 1)];
        if (ev->seq != seq - (uint64_t)i) continue;   // overwritten mid-copy
        static const char kn[6] = {'W', 'R', 'S', 'B', 'T', 'D'};
        char b[96];
        LOGE("  condev #%llu %c addr=%#x cpu=%u tid=%u lr=%s waiters=%d blocked=%u "
             "ret=%d",
             (unsigned long long)ev->seq, kn[ev->kind % 6], ev->addr, ev->cpu,
             ev->tid, describe_addr(e, ev->lr, b, sizeof b), ev->waiters,
             ev->blocked, ev->ret);
    }
}

// The object around each cond that has a live waiter. A std::condition_variable
// sits next to its mutex, and the predicate is usually a flag behind a pointer
// in the same object, so 16 words back from the cond are printed with symbols.
// For the libunity+0x545390 object in particular the flag the loop tests is
// [*[cond-8]] (the object's shared state pointer), which is printed explicitly.
void hostlibc_cond_context(emu *e) {
    sync_table *t = &g_sync[SYNC_KIND_COND];
    enum { CTX_MAX = 4, CTX_WORDS = 16 };
    struct ctx {
        uint32_t addr, cpu, tid, waiters, mutex;
        int64_t age_ms;
        uint32_t w[CTX_WORDS];
    } out[CTX_MAX];
    int shown = 0;
    emu_heap_lock(e);
    int64_t now = host_now_ns() / 1000000;
    for (int i = 0; i < t->cap && shown < CTX_MAX; i++) {
        sync_obj *o = t->slots[i].o;
        if (!t->slots[i].used || !o || o->waiters == 0) continue;
        out[shown].addr = t->slots[i].addr;
        out[shown].cpu = o->wait_cpu;
        out[shown].tid = o->wait_tid;
        out[shown].waiters = (uint32_t)o->waiters;
        out[shown].mutex = o->wait_mutex;
        out[shown].age_ms = now - o->wait_since_ms;
        for (int k = 1; k <= CTX_WORDS; k++)
            out[shown].w[k - 1] = u32_at(out[shown].addr - (uint32_t)k * 4);
        shown++;
    }
    emu_heap_unlock(e);
    for (int i = 0; i < shown; i++) {
        char line[1200];
        int off = snprintf(line, sizeof line,
                           "cond ctx %#x waiting-cpu=%u tid=%u waiters=%u "
                           "age=%lldms mutex=%#x:", out[i].addr, out[i].cpu,
                           out[i].tid, out[i].waiters, (long long)out[i].age_ms,
                           out[i].mutex);
        for (int k = 1; k <= CTX_WORDS; k++) {
            uint32_t v = out[i].w[k - 1];
            if (v == 0) {
                off += snprintf(line + off, sizeof line - off, " -%d=0", k * 4);
            } else {
                char ab[96];
                off += snprintf(line + off, sizeof line - off, " -%d=%#x[%s]",
                                k * 4, v, describe_addr(e, v, ab, sizeof ab));
            }
            if (off > (int)sizeof line - 200) break;
        }
        LOGE("%s", line);
        // The libunity+0x545390 wait loop tests *(*[cond-8]): print the pointer
        // and the word it points at, which is the predicate the guest re-checks
        // after every wake-up (0 = still waiting, non-zero = the edge arrived).
        uint32_t pp = out[i].w[1];   // cond-8
        if (pp && pp >= EMU_HEAP_BASE && pp < EMU_HEAP_BASE + EMU_HEAP_SIZE) {
            uint32_t pv = u32_at(pp);
            char ab[96];
            LOGE("cond ctx %#x predicate: [cond-8]=%#x -> [%#x]=%#x [%s]",
                 out[i].addr, pp, pp, pv,
                 describe_addr(e, pv, ab, sizeof ab));
        }
    }
}

static uint64_t pthread_create_fail_;
uint64_t hostlibc_pthread_create_failures(void) { return pthread_create_fail_; }

static uint32_t h_pthread_create(emu *e) {
    uint32_t id = 0;
    if (emu_thread_start(e, A2, A3, &id, 0) != 0) {
        __sync_fetch_and_add(&pthread_create_fail_, 1);
        LOGE("pthread_create: could not start a guest thread");
        return 11;   // EAGAIN
    }
    if (A0) *(uint32_t *)(uintptr_t)A0 = id;
    return 0;
}

static uint32_t h_pthread_join(emu *e) {
    uint32_t rv = 0;
    emu_exec_suspend();
    int rc = emu_thread_join(e, A0, &rv);
    emu_exec_resume();
    if (rc != 0) return 3;   // ESRCH
    if (A1) *(uint32_t *)(uintptr_t)A1 = rv;
    return 0;
}

// --- round 148: bionic's cleanup stack and pthread key destructors -----------
// Through round 147 both `__pthread_cleanup_push` and `__pthread_cleanup_pop` were
// `h_ret0`, and pthread_key_create threw its destructor argument away. That looked
// harmless ("the handlers simply never fire") and it was not:
//
// Mono's Boehm GC *helper* thread (start routine libmono+0x2c2a30, inside the GC
// cluster) pushes a cleanup routine, runs its work, and pops it with execute=1
// immediately before pthread_exit. That routine is the thread's own unregister
// from GC_threads. With the pop a no-op, the thread died while the collector's
// table still listed its tid (guest 1031 in round 147). The next stop-the-world
// sent SIGPWR to that tid, our shim found the CPU of a thread whose host thread was
// gone, and answered "delivered" (0) - so GC_suspend_all kept its ack count and
// ran Boehm's suspend handler on the *collector's* stack. The handler posts its ack
// and then waits in sigsuspend for the SIGXCPU that only the collector, now inside
// the delivery, could send. The whole process froze 0.085 s into the first `.awb`
// extraction.
//
// bionic's record is {prev, routine, arg} built on the guest stack; the thread's
// stack head lives on the CPU here for the same reason the key values do, and both
// exit paths (pthread_exit and "the entry returned") run what is left.
#define CLEANUP_LOG 16
static uint32_t key_dtor_[MAX_KEYS];
static int key_n_;
static uint64_t cleanup_pushes_, cleanup_pops_, cleanup_ran_, cleanup_skipped_;
static int cleanup_logged_;

static uint32_t u32_read(uint32_t a) {
    uint32_t v = 0;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}
static void u32_write(uint32_t a, uint32_t v) {
    memcpy((void *)(uintptr_t)a, &v, 4);
}

// Run one registered routine as guest code with the dying thread's context (the
// same route a `pthread_once` initialiser takes: a nested call, which for a thread
// inside a host call means a temporary CPU carrying its identity and key values).
static uint32_t cleanup_call(emu *e, emu_cpu *c, uint32_t fn, uint32_t arg,
                             const char *why) {
    uint32_t lo = EMU_MODULE_BASE, hi = EMU_ARENA_BASE + (e ? e->arena_size : 0);
    if (!fn || fn < lo || fn >= hi) {
        cleanup_skipped_++;
        if (cleanup_logged_ < CLEANUP_LOG) {
            cleanup_logged_++;
            LOGE("thread cleanup: %s routine %#x is not a guest address; skipped "
                 "(thread %u tid=%u)", why, fn, c ? c->id : 0,
                 c ? c->guest_tid : 0);
        }
        return 0;
    }
    char b[96];
    const char *nm = describe_addr(e, fn, b, sizeof b);
    uint32_t r = emu_call(e, fn, &arg, 1);
    cleanup_ran_++;
    if (cleanup_logged_ < CLEANUP_LOG) {
        cleanup_logged_++;
        LOGE("thread cleanup: %s -> routine %#x(%#x) [%s] returned %#x "
             "(thread %u tid=%u)", why, fn, arg, nm, r, c ? c->id : 0,
             c ? c->guest_tid : 0);
    }
    return r;
}

static uint32_t h_pthread_cleanup_push(emu *e) {
    emu_cpu *c = GCPU;
    (void)e;
    if (!c || !A0 || !guest_range_ok(A0, 12)) {
        cleanup_skipped_++;
        return 0;
    }
    u32_write(A0 + 0, c->cleanup_stack);   // prev
    u32_write(A0 + 4, A1);                 // routine
    u32_write(A0 + 8, A2);                 // arg
    c->cleanup_stack = A0;
    cleanup_pushes_++;
    if (cleanup_logged_ < CLEANUP_LOG) {
        cleanup_logged_++;
        char b[96];
        LOGE("thread cleanup: push #%llu buf=%#x routine=%#x [%s] arg=%#x | head "
             "%#x -> %#x (thread %u tid=%u)",
             (unsigned long long)cleanup_pushes_, A0, A1,
             describe_addr(e, A1, b, sizeof b), A2,
             u32_read(A0), c->cleanup_stack, c->id, c->guest_tid);
    }
    return 0;
}

static uint32_t h_pthread_cleanup_pop(emu *e) {
    emu_cpu *c = GCPU;
    if (!c || !A0 || !guest_range_ok(A0, 12)) {
        cleanup_skipped_++;
        return 0;
    }
    uint32_t prev = u32_read(A0 + 0);
    uint32_t fn = u32_read(A0 + 4);
    uint32_t arg = u32_read(A0 + 8);
    c->cleanup_stack = prev;
    cleanup_pops_++;
    if (!I1) return 0;
    // bionic: pop with execute != 0 runs the routine. This is the call Mono's GC
    // helper thread makes on its way out.
    if (cleanup_logged_ < CLEANUP_LOG) {
        cleanup_logged_++;
        char b[96];
        LOGE("thread cleanup: pop buf=%#x execute=1 -> routine %#x [%s] arg=%#x "
             "(thread %u tid=%u)", A0, fn, describe_addr(e, fn, b, sizeof b), arg,
             c->id, c->guest_tid);
    }
    cleanup_call(e, c, fn, arg, "pthread_cleanup_pop(execute=1)");
    return 0;
}

// The exit path both pthread_exit and the thread trampoline take.
void hostlibc_thread_exit(emu *e, emu_cpu *c, const char *why) {
    if (!e || !c) return;
    // From here on a stop-the-world tkill for this thread must answer ESRCH (see
    // host_sig_pending_traced): it will never run guest code again.
    c->exiting = 1;
    LOGE("thread exit (%s): thread %u tid=%u, cleanup stack head=%#x, %d key(s)",
         why ? why : "?", c->id, c->guest_tid, c->cleanup_stack, key_n_);
    hostlibc_delivery_identity(e, c->guest_tid, "thread exit (before cleanups)");
    int n = 0;
    while (c->cleanup_stack && n < 64) {
        uint32_t buf = c->cleanup_stack;
        if (!guest_range_ok(buf, 12)) break;
        uint32_t prev = u32_read(buf + 0);
        uint32_t fn = u32_read(buf + 4);
        uint32_t arg = u32_read(buf + 8);
        c->cleanup_stack = prev;
        cleanup_call(e, c, fn, arg, "thread exit (remaining cleanup)");
        n++;
    }
    if (c->cleanup_stack)
        LOGE("thread exit: cleanup stack still holds %#x after %d handlers "
             "(thread %u tid=%u)", c->cleanup_stack, n, c->id, c->guest_tid);
    // pthread key destructors, in passes until none ran (bionic's
    // PTHREAD_DESTRUCTOR_ITERATIONS is 4). The slot is cleared *before* the call so
    // a destructor that stores a new value gets another pass.
    for (int pass = 0; pass < 4; pass++) {
        int ran = 0;
        for (int k = 0; k < key_n_ && k < MAX_KEYS; k++) {
            uint32_t v = c->tls_values[k];
            if (!v || !key_dtor_[k]) continue;
            c->tls_values[k] = 0;
            cleanup_call(e, c, key_dtor_[k], v, "pthread key destructor");
            ran = 1;
        }
        if (!ran) break;
    }
    hostlibc_delivery_identity(e, c->guest_tid, "thread exit (after cleanups)");
}

static uint32_t h_pthread_key_create(emu *e) {
    (void)e;
    if (key_n_ >= MAX_KEYS) return 11;
    int k = key_n_++;
    uint32_t dtor = A1;
    key_dtor_[k] = dtor;
    if (A0) *(uint32_t *)(uintptr_t)A0 = (uint32_t)k;
    if (dtor) {
        // The only key in libmono with a destructor is the thread-exit hook
        // created by mono_thread_init (0x23953c -> mono_thread_detach); naming it
        // here says which teardown path a dying thread will take.
        char b[96];
        LOGE("pthread_key_create: key %d destructor=%#x [%s] (it will run on "
             "thread exit)", k, dtor, describe_addr(e, dtor, b, sizeof b));
    }
    return 0;
}
static uint32_t h_pthread_key_delete(emu *e) { (void)e; return 0; }
// Round 121: the key->value table lives with the CPU, not with the host thread.
// A delivery runs the handler on a temporary CPU on the delivering host thread;
// a host-thread-local table would hand it the wrong thread's values.
static uint32_t h_pthread_getspecific(emu *e) {
    (void)e;
    return GCPU ? GCPU->tls_values[I0 & 63] : 0;
}
static uint32_t h_pthread_setspecific(emu *e) {
    (void)e;
    if (GCPU) GCPU->tls_values[I0 & 63] = A1;
    return 0;
}

static uint32_t h_pthread_mutex_init(emu *e) {
    if (!sync_mutex(e, A0, 1)) return 12;
    if (A0) *(uint32_t *)(uintptr_t)A0 = 0;
    return 0;
}
static uint32_t h_pthread_mutex_lock(emu *e) {
    pthread_mutex_t *m = sync_mutex(e, A0, 1);
    if (!m) return 22;
    // A guest mutex may be held by another guest thread, which can only run
    // once this thread steps out of the interpreter.
    sync_obj *o = sync_mutex_obj(e, A0, 0);
    emu_cpu *c = GCPU;
    // Round 144: name the holder and the waiter. trylock first, so the common
    // uncontended case costs one atomic and the census learns who owns it.
    if (pthread_mutex_trylock(m) == 0) {
        if (o) {
            if (o->owner_depth == 0) {
                o->owner_cpu = c ? c->id : 0xffffffffu;
                o->owner_tid = c ? c->guest_tid : 0;
            }
            o->owner_depth++;
        }
        return 0;
    }
    if (o) {
        if (o->waiters == 0 && c) {
            o->wait_cpu = c->id;
            o->wait_tid = c->guest_tid;
            o->wait_since_ms = host_now_ns() / 1000000;
            o->wait_lr = c->lr;
        }
        o->waiters++;
        o->nwait++;
    }
    emu_exec_suspend();
    // Round 148: not pthread_mutex_lock - a blocking acquire must be able to run a
    // pending suspend handler. The collector that suspends this thread can be the
    // thread holding this very mutex (that is the round-148 cycle), and a handler
    // queued behind an uninterruptible acquire would never be delivered.
    int r = mutex_lock_sliced(e, m, "pthread_mutex_lock");
    emu_exec_resume();
    if (o) {
        if (o->waiters > 0) o->waiters--;
        if (r == 0) {
            if (o->owner_depth == 0) {
                o->owner_cpu = c ? c->id : 0xffffffffu;
                o->owner_tid = c ? c->guest_tid : 0;
            }
            o->owner_depth++;
        }
    }
    return (uint32_t)r;
}
static uint32_t h_pthread_mutex_trylock(emu *e) {
    pthread_mutex_t *m = sync_mutex(e, A0, 1);
    return m ? (uint32_t)pthread_mutex_trylock(m) : 22;
}
static uint32_t h_pthread_mutex_unlock(emu *e) {
    pthread_mutex_t *m = sync_mutex(e, A0, 0);
    if (!m) return 22;
    sync_obj *o = sync_mutex_obj(e, A0, 0);
    uint32_t r = (uint32_t)pthread_mutex_unlock(m);
    if (o && r == 0) {
        if (o->owner_depth > 0) o->owner_depth--;
        if (o->owner_depth == 0) {
            o->owner_cpu = 0xffffffffu;
            o->owner_tid = 0;
        }
    }
    return r;
}
// Forgets the host object for a guest address. Destroying without forgetting
// leaves a destroyed pthread object in the table, and the next init at the same
// address hands it out again: pthread_mutex_lock on a destroyed mutex hangs.
// Destroys the host object and returns its slot to the free list (round 117:
// the tables grow with live objects, not with lifetime creations).
static void sync_forget(emu *e, uint32_t addr, int kind) {
    if (kind < 0 || kind >= SYNC_KINDS) return;
    sync_table *t = &g_sync[kind];
    emu_heap_lock(e);
    if (t->hcap) {
        unsigned b = (unsigned)((addr >> 2) & (unsigned)(t->hcap - 1));
        int prev = -1;
        for (int i = t->hash[b]; i >= 0; i = t->slots[i].next) {
            if (t->slots[i].used && t->slots[i].addr == addr) {
                sync_obj *o = t->slots[i].o;
                if (o && (t->kind == SYNC_KIND_SEM || t->kind == SYNC_KIND_COND) &&
                    o->waiters > 0) {
                    // Round 133/142: a guest may destroy a semaphore - or a
                    // condition variable - while a thread is parked in it (POSIX
                    // calls that undefined). Freeing the host object under the
                    // waiter is a use-after-free, and for a cond it also means
                    // the next signal would go to a *new* object at the same
                    // address while the parked thread waits on a destroyed one.
                    // Keep the object and let the last waiter release it.
                    o->orphan = 1;
                    static int deferred;
                    if (deferred < 8) {
                        deferred++;
                        LOGE("%s_destroy(%#x): %d waiter(s) inside the wait; the "
                             "host object is kept until the last one leaves",
                             t->kind == SYNC_KIND_SEM ? "sem" : "cond", addr,
                             o->waiters);
                    }
                    if (t->kind == SYNC_KIND_COND)
                        cond_ev_push(5, addr, o->waiters, 0, 0);   // D: destroy with waiter
                } else if (o) {
                    if (t->kind == SYNC_KIND_MUTEX)
                        pthread_mutex_destroy(&o->m);
                    else if (t->kind == SYNC_KIND_COND)
                        pthread_cond_destroy(&o->c);
                    else
                        sem_destroy(&o->s);
                    free(o);
                    t->slots[i].o = 0;
                }
                t->slots[i].used = 0;
                if (prev < 0)
                    t->hash[b] = t->slots[i].next;
                else
                    t->slots[prev].next = t->slots[i].next;
                t->used--;
                t->ndestroy++;
                break;
            }
            prev = i;
        }
    }
    emu_heap_unlock(e);
}

static uint32_t h_pthread_mutex_destroy(emu *e) {
    sync_forget(e, A0, 0);
    return 0;
}
static uint32_t h_pthread_cond_init(emu *e) {
    sync_obj *o = sync_cond_obj(e, A0, 1);
    if (!o) return 12;
    if (GCPU) {
        o->init_pc = GCPU->pc;
        o->init_lr = GCPU->lr;
    }
    if (A0) *(uint32_t *)(uintptr_t)A0 = 0;
    return 0;
}
static uint32_t h_pthread_cond_wait(emu *e) {
    // A waiter that has to *create* the object may already have missed the
    // signal: the signaller looked the address up with create=0 and found
    // nothing, so it dropped the wake-up. That is a deadlock which looks exactly
    // like a predicate that never becomes true, so it is reported.
    sync_obj *o = sync_cond_obj(e, A0, 0);
    if (!o) {
        static int created;
        if (created < 16) {
            created++;
            LOGE("cond_wait(%#x): object did not exist yet - an earlier signal "
                 "was dropped", A0);
        }
        o = sync_cond_obj(e, A0, 1);
    }
    if (!o) return 22;
    pthread_mutex_t *m = sync_mutex(e, A1, 1);
    if (!m) return 22;
    // Round 142: the per-object census and one ring event per wait entry, so a
    // wait that never returns is visible in the last 64 events with its caller.
    if (GCPU) o->wait_lr = GCPU->lr;
    o->wait_mutex = A1;
    o->nwait++;
    {
        int w = 0;
        emu_heap_lock(e);
        w = ++o->waiters;
        if (w == 1 && GCPU) {
            o->wait_cpu = GCPU->id;
            o->wait_tid = GCPU->guest_tid;
            o->wait_since_ms = host_now_ns() / 1000000;
        }
        emu_heap_unlock(e);
    }
    uint64_t ev_seq = cond_ev_push(0, A0, o->waiters, 0, 0);   // W: entered
    // Round 118: the 2 s bound is unchanged, but the wait is sliced into 20 ms
    // wakeups so a pending guest signal reaches this thread while it is parked
    // here (Boehm suspends threads by signalling them).
    int64_t deadline = host_now_ns() + 2000000000LL;
    static int reported;
    emu_exec_suspend();
    blocked_call(GCPU);
    int r = 0;
    int blocked = 0;
    for (;;) {
        int64_t now = host_now_ns();
        int64_t left = deadline - now;
        if (left < 0) left = 0;
        int64_t when = now + (left < BLOCK_SLICE_NS ? left : BLOCK_SLICE_NS);
        struct timespec ts;
        ts.tv_sec = (time_t)(when / 1000000000LL);
        ts.tv_nsec = (long)(when % 1000000000LL);
        r = cond_wait_once(e, o, m, &ts);
        if (r == 0) break;
        if (r != ETIMEDOUT) break;
        if (!blocked) {
            blocked = 1;
            o->nblocked++;
            cond_ev_mark_blocked(ev_seq);
        }
        if (blocked_tick(GCPU)) {
            r = EINTR;
            break;
        }
        if (host_now_ns() >= deadline) {
            r = ETIMEDOUT;
            break;
        }
    }
    emu_exec_resume();
    // Round 142: a wake really arrived only when the host wait returned 0; a
    // 2 s deadline is a timeout, not a wake-up, and the distinction is what the
    // nwake/ntimeout split is for. An object destroyed while this thread was
    // parked is released here, by the last waiter (same rule as a semaphore in
    // round 133), never by the destroyer.
    int freeit = 0;
    int left_waiters = 0;
    emu_heap_lock(e);
    if (o->waiters > 0) o->waiters--;
    left_waiters = o->waiters;
    if (o->waiters == 0) {
        o->wait_cpu = 0xffffffffu;
        o->wait_tid = 0;
        if (o->orphan) freeit = 1;
    }
    emu_heap_unlock(e);
    if (r == 0) o->nwake++;
    else if (r == ETIMEDOUT) o->ntimeout++;
    cond_ev_push(1, A0, left_waiters, blocked, (int)r);          // R: returned
    if (freeit) free(o);
    // A guest that waits for a signal nobody sends (a worker that exited, a job
    // system that was never started) would otherwise hang the process with no
    // CPU use at all. Timing out and reporting success makes the caller re-check
    // its predicate, which is what every cond_wait loop does anyway.
    if (r == ETIMEDOUT) {
        blocked_expired(GCPU);
        if (reported < 8) {
            reported++;
            LOGE("pthread_cond_wait(%#x) timed out after 2 s; reporting a wake-up",
                 A0);
        }
        return 0;
    }
    return (uint32_t)r;
}
static uint32_t h_pthread_cond_signal(emu *e) {
    sync_obj *o = sync_cond_obj(e, A0, 0);
    if (!o) {
        static int missed;
        if (missed < 16) {
            missed++;
            LOGE("cond_signal(%#x): no wait object - the signal is lost", A0);
        }
        cond_ev_push(2, A0, -1, 0, 0);
        return 0;
    }
    o->nsignal++;
    if (GCPU) o->sig_lr = GCPU->lr;
    if (o->waiters == 0) o->nlost++;
    cond_ev_push(2, A0, o->waiters, 0, 0);
    // Round 148: the gate makes "wait on the condition" and "bump the generation"
    // atomic, so a wake-up can never be lost between a waiter's deadline check and
    // its sleep (the same reason the host condvar needs a mutex).
    pthread_mutex_lock(&o->gate);
    o->cseq++;
    int r = pthread_cond_signal(&o->c);
    pthread_mutex_unlock(&o->gate);
    return (uint32_t)r;
}
static uint32_t h_pthread_cond_broadcast(emu *e) {
    sync_obj *o = sync_cond_obj(e, A0, 0);
    if (!o) {
        cond_ev_push(3, A0, -1, 0, 0);
        return 0;
    }
    o->nbcast++;
    if (GCPU) o->bcast_lr = GCPU->lr;
    if (o->waiters == 0) o->nlost++;
    cond_ev_push(3, A0, o->waiters, 0, 0);
    pthread_mutex_lock(&o->gate);
    o->cseq++;
    int r = pthread_cond_broadcast(&o->c);
    pthread_mutex_unlock(&o->gate);
    return (uint32_t)r;
}
static uint32_t h_pthread_cond_destroy(emu *e) {
    sync_forget(e, A0, 1);
    return 0;
}

static uint32_t h_sem_init(emu *e) {
    sync_slot *sl = sync_sem_slot(e, A0, 1);
    if (!sl) return 22;
    sync_obj *o = sl->o;
    if (GCPU) {
        o->init_pc = GCPU->pc;
        o->init_lr = GCPU->lr;
    }
    if (A0) *(uint32_t *)(uintptr_t)A0 = 0;
    return (uint32_t)sem_init(&o->s, 0, (unsigned)A2);
}
static uint32_t h_sem_post(emu *e) {
    sync_slot *sl = sync_sem_slot(e, A0, 1);
    if (!sl) return 22;
    sync_obj *o = sl->o;
    o->npost++;
    if (GCPU) o->post_lr = GCPU->lr;
    int r = sem_post(&o->s);
    // Round 133: a post is recorded with the value *after* it, whether or not a
    // waiter was present: a counting semaphore keeps the increment, and the ring
    // is what proves (or disproves) that for the semaphore in question.
    int v = -1;
    sem_getvalue(&o->s, &v);
    sem_ev_push(2, A0, 0, v, r);
    return (uint32_t)r;
}

// --- round 124: walk Mono's GC_threads table at the stop-the-world waits -----
//
// The offline disassembly (handoff/GC_STOP_WORLD_ANALYSIS.md) puts GC_threads at
// libmono+0x3bb614 (128 buckets, singly linked), GC_stop_count at +0x3bbd98, the
// stop-world "self" (the collector's pthread_self, written by GC_suspend_all) at
// +0x3bbda0 and the shared ack semaphore at +0x3bbda4. GC_suspend_all increments
// its send count before each tkill and skips the same four filters applied below,
// so the passing-node count is exactly what one pass would have sent to; the
// collector's n and i live at [fp-20]/[fp-16] of GC_stop_world_core.
//
// The walk is triggered (a) when a CPU enters the ack wait at 0x2c3868 - before
// it blocks - and (b) from the 4 s thread dump while that wait is occupied. A
// passing count that does not match the tkill count, or a node whose tid
// resolves to no CPU, names the culprit instead of inferring it.
#define GCSW_THREADS   0x3bb614u
#define GCSW_STOPCOUNT 0x3bbd98u
#define GCSW_SELF      0x3bbda0u
#define GCSW_ACK_SEM   0x3bbda4u
#define GCSW_ACK_LR    0x2c386cu   // return address of the 0x2c3868 sem_wait
#define GCSW_RESUME_LR 0x2c3ad4u   // return address of the resume sem_wait
// Round 126: mono_signal_handlers[64] (mono-signal-handler.c). The trampoline at
// libmono+0x2c3f14 loads handlers[sig] and calls it with the signal number, so
// the handler a signal really runs is this table's entry, not the sa_handler the
// guest installed (that one is the trampoline itself).
#define GSIG_HANDLERS  0x39fa9cu

static uint32_t mono_base_of(emu *e) {
    for (int i = 0; i < e->nmods; i++) {
        if (!e->mods[i].used) continue;
        const char *p = e->mods[i].path;
        const char *b = strrchr(p, '/');
        b = b ? b + 1 : p;
        if (!strcmp(b, "libmono.so")) return e->mods[i].base;
    }
    return 0;
}

static uint32_t u32_at(uint32_t a) {
    uint32_t v = 0;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}static uint16_t u16_at(uint32_t a) {
    uint16_t v = 0;
    memcpy(&v, (const void *)(uintptr_t)a, 2);
    return v;
}

static uint32_t module_base_of(emu *e, const char *want) {
    for (int i = 0; i < e->nmods; i++) {
        if (!e->mods[i].used) continue;
        const char *p = e->mods[i].path;
        const char *b = strrchr(p, '/');
        b = b ? b + 1 : p;
        if (!strcmp(b, want)) return e->mods[i].base;
    }
    return 0;
}

// Round 133: the words the frame thread's loop reads.
//
// The state header called libunity+0x52ae08 "the poll loop". Disassembled, it is
// not a spin on a flag: it takes the job-queue mutex (libunity+0x113c350), reads
// two words of the queue object at libunity+0x113c328 (+0x8 and +0x18) and
// returns when they are equal, otherwise drains between them. The actual loop is
// libunity+0x337cd4 -> 0x2fc3d8 -> [0x529b44 tick][Sleep(0.01)], and the tick
// function increments a counter at libunity+0x113cac0 once per iteration. So the
// dump prints the two compared words and the counter's delta: words that stay
// equal while the counter climbs are an idle player loop, not a blocked loader.
// Offsets are from this build (17,768,036-byte libunity.so) and are guarded by the
// module span, exactly like the Mono offsets above.
void hostlibc_loop_probe(emu *e) {
    static uint32_t prev_tick;
    static int prev_valid;
    uint32_t base = module_base_of(e, "libunity.so");
    if (!base) return;
    uint32_t span = 0;
    for (int i = 0; i < e->nmods; i++) {
        if (!e->mods[i].used || e->mods[i].base != base) continue;
        span = e->mods[i].span;
        break;
    }
    if (span < 0x113cac4u) {
        static int warned;
        if (!warned) {
            warned = 1;
            LOGE("frame loop probe: libunity span %#x does not cover the probe "
                 "offsets; skipped", span);
        }
        return;
    }
    uint32_t q8 = u32_at(base + 0x113c330);
    uint32_t q18 = u32_at(base + 0x113c340);
    uint32_t mutex = base + 0x113c350;
    uint32_t tick = u32_at(base + 0x113cac0);
    uint32_t delta = prev_valid ? tick - prev_tick : 0;
    prev_tick = tick;
    prev_valid = 1;
    LOGE("frame loop probe: queue[libunity+0x113c330]=%#x queue[+0x113c340]=%#x "
         "(equal=%d) mutex=%#x | tick counter(libunity+0x113cac0)=%u (+%u since "
         "last dump)", q8, q18, q8 == q18, mutex, tick, delta);
}

// Round 126: what decides whether Boehm's suspend handler can leave its loop -
// Mono's per-signal handler table (the sa_handler Mono installs is the trampoline
// at libmono+0x2c3f14, which dispatches through mono_signal_handlers[] at
// libmono+0x39fa9c) and this thread's GC_thread node (signal at +0x0c is what the
// loop polls, last_stop_count at +0x10 decides which suspend path runs). Read-only.
static void susp_dump_state(emu *e, emu_cpu *c, const char *why) {
    uint32_t base = mono_base_of(e);
    if (!base || !c) return;
    uint32_t lo = EMU_ARENA_BASE, hi = EMU_ARENA_BASE + e->arena_size;
    uint32_t h24 = u32_at(base + GSIG_HANDLERS + 24 * 4);
    uint32_t h30 = u32_at(base + GSIG_HANDLERS + 30 * 4);
    uint32_t node = 0;
    for (int b = 0; b < 128 && !node; b++) {
        uint32_t p = u32_at(base + GCSW_THREADS + (uint32_t)b * 4);
        for (int k = 0; p && k < 4096; k++) {
            if (p < lo || p + 0x24 > hi || (p & 3)) break;
            if (u32_at(p + 8) == c->guest_tid) { node = p; break; }
            p = u32_at(p);
        }
    }
    LOGE("sigsuspend state (%s): handlers[24]=%#x handlers[30]=%#x | node=%#x "
         "signal=%u last_stop=%u stop_count=%u (thread %u tid=%u)",
         why, h24, h30, node, node ? u32_at(node + 0x0c) : 0,
         node ? u32_at(node + 0x10) : 0, u32_at(base + GCSW_STOPCOUNT), c->id,
         c->guest_tid);
    // The handler's own frame: its call site (lr) and the GC_thread node it saved
    // at [fp-24]. If that node differs from the one above, the loop is polling a
    // different node than the resume handler writes.
    {
        uint32_t me = 0;
        uint32_t fp = c->fp;
        if (fp >= lo + 32 && fp + 4 <= hi) me = u32_at(fp - 24);
        uint32_t st_ptr = (me >= lo && me + 0x24 <= hi) ? u32_at(me + 0x14) : 0;
        uint32_t st_end = (me >= lo && me + 0x24 <= hi) ? u32_at(me + 0x1c) : 0;
        LOGE("sigsuspend state (%s): lr=%#x fp=%#x me=%#x me.signal=%u "
             "me.last_stop=%u", why, c->lr, fp, me,
             (me >= lo && me + 0x24 <= hi) ? u32_at(me + 0x0c) : 0xffffffffu,
             (me >= lo && me + 0x24 <= hi) ? u32_at(me + 0x10) : 0xffffffffu);
        // Round 135: the range the collector will scan once this thread is
        // suspended. GC_suspend_handler stores its own frame address in
        // me->stop_info.stack_ptr (GC_thread+0x14) and GC_push_all_stacks walks
        // [stack_ptr, stack_end) word by word (stop_info's end is at +0x1c), so
        // these two words are the whole cost of the stop-the-world pause.
        LOGE("sigsuspend state (%s): scan range stack_ptr(me+0x14)=%#x "
             "stack_end(me+0x1c)=%#x = %d KiB", why, st_ptr, st_end,
             (st_ptr && st_end > st_ptr) ? (int)((st_end - st_ptr) >> 10) : 0);
    }
}

void hostlibc_resume_probe(emu *e, uint32_t guest_tid, const char *why) {
    uint32_t base = mono_base_of(e);
    if (!base) return;
    uint32_t lo = EMU_ARENA_BASE, hi = EMU_ARENA_BASE + e->arena_size;
    uint32_t node = 0;
    for (int b = 0; b < 128 && !node; b++) {
        uint32_t p = u32_at(base + GCSW_THREADS + (uint32_t)b * 4);
        for (int k = 0; p && k < 4096; k++) {
            if (p < lo || p + 0x24 > hi || (p & 3)) break;
            if (u32_at(p + 8) == guest_tid) { node = p; break; }
            p = u32_at(p);
        }
    }
    // node is the GC_thread the suspend loop polls; signal (offset +0x0c) is what
    // it reads to decide whether to keep suspending after the handler returns.
    LOGE("resume probe (%s): tid=%u node=%#x signal=%d last_stop=%u stop_count=%u",
         why, guest_tid, node, node ? (int)u32_at(node + 0x0c) : -1,
         node ? u32_at(node + 0x10) : 0, u32_at(base + GCSW_STOPCOUNT));
}

// Round 135: the exact question the guest asks at the top of Boehm's suspend and
// resume handlers, answered here instead of inferred from behaviour. Both
// handlers call GC_lookup_thread(pthread_self()); GC_lookup_thread hashes
// pthread & 127 into GC_threads[] and walks that bucket calling
// pthread_equal(node->id, pthread) - node->id is the pthread_t at +0x04, and the
// separate tid field is at +0x08. If this reports no pthread_equal match, the
// guest's `me` is NULL and `me->signal = 24` faults at 0xc, which is exactly the
// round-134 wall; printing the identity the delivery carried (guest_tid) next to
// the bucket and both match counts says which link broke.
void hostlibc_delivery_identity(emu *e, uint32_t pthread, const char *why) {
    uint32_t base = mono_base_of(e);
    if (!base) return;
    uint32_t lo = EMU_ARENA_BASE, hi = EMU_ARENA_BASE + e->arena_size;
    int bucket = (int)(pthread & 127);
    int chain = 0, np = 0, nt = 0;
    uint32_t node = 0;
    uint32_t p = u32_at(base + GCSW_THREADS + (uint32_t)bucket * 4);
    while (p && chain < 4096) {
        chain++;
        if (p < lo || p + 0x24 > hi || (p & 3)) {
            LOGE("identity probe (%s): bucket %d node %#x is not a valid "
                 "GC_thread; chain ends", why, bucket, p);
            break;
        }
        uint32_t next = u32_at(p + 0x00);
        if (u32_at(p + 0x04) == pthread) { np++; if (!node) node = p; }
        if (u32_at(p + 0x08) == pthread) { nt++; if (!node) node = p; }
        p = next;
    }
    LOGE("identity probe (%s): pthread=%u -> GC_threads[%d] chain=%d "
         "pthread_equal-match=%d tid-match=%d node=%#x -> guest lookup %s",
         why, pthread, bucket, chain, np, nt, node,
         np ? "FOUND" : "NULL (me is NULL, me->signal at +0xc would fault)");
}

void hostlibc_gc_walk(emu *e, const char *why) {
    uint32_t base = mono_base_of(e);
    if (!base) return;
    uint32_t tbl = base + GCSW_THREADS;
    uint32_t lo = EMU_ARENA_BASE;
    uint32_t hi = EMU_ARENA_BASE + e->arena_size;
    uint32_t stop_count = u32_at(base + GCSW_STOPCOUNT);
    uint32_t self = u32_at(base + GCSW_SELF);

    // Which CPU is parked in the ack wait right now (it keeps the caller's lr
    // and fp from the thunk entry, so the frame numbers below are that frame).
    emu_cpu *col = 0;
    for (int i = -1; i < EMU_MAX_THREADS && !col; i++) {
        emu_cpu *x = i < 0 ? &e->main_cpu : e->cpus[i];
        if (x && x->lr == base + GCSW_ACK_LR) col = x;
    }
    if (!col) {
        // Nothing is waiting on the ack loop: no state to explain in a 4 s tick.
        if (!strcmp(why, "threaddump")) return;
    }
    int nn = -1, ii = -1, spin = -1, sret = -1;
    if (col && col->fp >= lo + 32 && col->fp + 4 <= hi) {
        nn = (int)u32_at(col->fp - 20);
        ii = (int)u32_at(col->fp - 16);
        spin = (int)u32_at(col->fp - 24);
        sret = (int)u32_at(col->fp - 32);
    }
    LOGE("gcsw(%s): libmono=%#x tbl=%#x stop_count=%u self=%u collector=%s",
         why, base, tbl, stop_count, self,
         col ? "ack-wait" : "none");
    if (col)
        LOGE("gcsw: collector cpu=%d tid=%u fp=%#x sp=%#x n=%d i=%d spin=%d "
             "last_sem_ret=%d | node frame [fp-20]=n [fp-16]=i [fp-24]=spin "
             "[fp-32]=lastret",
             col->id, col->guest_tid, col->fp, col->sp, nn, ii, spin, sret);

    int nodes = 0, passing = 0;
    uint32_t seen_id[64], seen_tid[64], seen_addr[64];
    int nseen = 0;
    for (int b = 0; b < 128; b++) {
        uint32_t p = u32_at(tbl + (uint32_t)b * 4);
        int follow = 0;
        while (p && follow < 4096) {
            follow++;
            if (p < lo || p + 0x24 > hi || (p & 3)) {
                LOGE("gcsw:   b=%d node=%#x is not a valid GC_thread "
                     "(outside the arena or misaligned); chain ends", b, p);
                break;
            }
            uint32_t next = u32_at(p + 0x00);
            uint32_t pid = u32_at(p + 0x04);
            uint32_t tid = u32_at(p + 0x08);
            int32_t sig = (int32_t)u32_at(p + 0x0c);
            uint32_t last = u32_at(p + 0x10);
            uint16_t flags = u16_at(p + 0x18);
            uint16_t blocking = u16_at(p + 0x1a);
            // tid -> CPU exactly as host_sig_pending_traced resolves it, minus
            // the caller fallback: a tid with no CPU is the dangerous case.
            int cpu = -1;
            for (int i = -1; i < EMU_MAX_THREADS && cpu < 0; i++) {
                emu_cpu *x = i < 0 ? &e->main_cpu : e->cpus[i];
                if (x && x->guest_tid == tid) cpu = (int)x->id;
            }
            const char *verdict = "PASS";
            if (pid == self) verdict = "SKIP self";
            else if (flags & 1) verdict = "SKIP finished";
            else if (last == stop_count) verdict = "SKIP acked";
            else if (blocking != 0) verdict = "SKIP blocking";
            if (!strcmp(verdict, "PASS")) passing++;
            char dup[80];
            dup[0] = 0;
            for (int k = 0; k < nseen; k++) {
                if (seen_id[k] == pid && pid)
                    snprintf(dup, sizeof dup, " dup-pthread-of=%#x", seen_addr[k]);
                else if (seen_tid[k] == tid && tid)
                    snprintf(dup, sizeof dup, " dup-tid-of=%#x", seen_addr[k]);
            }
            LOGE("gcsw:   b=%d node=%#x next=%#x pthread=%u tid=%u sig=%d "
                 "last_stop=%#x flags=%#x blocking=%#x cpu=%d -> %s%s%s",
                 b, p, next, pid, tid, sig, last, flags, blocking, cpu, verdict,
                 dup, cpu < 0 ? " (no cpu: tkill would fall back to the caller)" : "");
            nodes++;
            if (nseen < 64) {
                seen_id[nseen] = pid;
                seen_tid[nseen] = tid;
                seen_addr[nseen] = p;
                nseen++;
            }
            p = next;
        }
    }

    // Round 148: sig[] grew by `gone` (a send answered ESRCH because the target had
    // exited) and `parkedq` (a parked target queued instead of delivered on the
    // sender's stack). Both are what makes the collection finish.
    uint64_t sig[11] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    emu_sig_stats(sig);
    uint64_t sw = 0, sb = 0, sp = 0;
    int sval = -2;
    sync_slot *sl = sync_sem_slot(e, base + GCSW_ACK_SEM, 0);
    if (sl && sl->o) {
        sw = sl->o->nwait;
        sb = sl->o->nblocked;
        sp = sl->o->npost;
        if (sem_getvalue(&sl->o->s, &sval) != 0) sval = -2;
    }
    LOGE("gcsw: summary nodes=%d passing=%d | collector n=%d i=%d lastret=%d | "
         "sem %#x waits=%llu blocked=%llu posts=%llu value=%d | tkill-path "
         "queued=%llu sync=%llu nested=%llu depth2=%llu sig24=%llu fallback=%llu "
         "pendingticks=%llu gone=%llu parkedq=%llu",
         nodes, passing, nn, ii, sret, base + GCSW_ACK_SEM,
         (unsigned long long)sw, (unsigned long long)sb,
         (unsigned long long)sp, sval, (unsigned long long)sig[0],
         (unsigned long long)sig[3], (unsigned long long)sig[4],
         (unsigned long long)sig[5], (unsigned long long)sig[6],
         (unsigned long long)sig[7], (unsigned long long)sig[8],
         (unsigned long long)sig[9], (unsigned long long)sig[10]);
}

static uint32_t h_sem_wait(emu *e) {
    sync_slot *sl = sync_sem_slot(e, A0, 1);
    if (!sl) return 22;
    {
        // Round 124: entering a stop-the-world wait. Walk the table before the
        // collector blocks, because once it is blocked nothing else observes it.
        uint32_t mb = mono_base_of(e);
        if (mb && A0 == mb + GCSW_ACK_SEM && GCPU) {
            static int ack_entries, resume_entries;
            if (GCPU->lr == mb + GCSW_ACK_LR) {
                if (ack_entries < 8) {
                    ack_entries++;
                    LOGE("gcsw: suspend-ack wait entry #%d (caller %#x)",
                         ack_entries, GCPU->lr);
                    hostlibc_gc_walk(e, "ack-wait-entry");
                }
            } else if (GCPU->lr == mb + GCSW_RESUME_LR) {
                if (resume_entries < 8) {
                    resume_entries++;
                    LOGE("gcsw: RESUME-ack wait entry #%d (caller %#x): the world "
                         "is being restarted", resume_entries, GCPU->lr);
                }
            }
        }
    }
    sem_t *s = &sl->o->s;
    // Round 133: keep the stable object, not the table slot: the slot array can
    // realloc while this thread is parked, and the pre-133 code wrote the census
    // through the slot after every timeout.
    sync_obj *o = sl->o;
    o->nwait++;
    o->waiters++;
    if (o->waiters == 1 && GCPU) {
        o->wait_cpu = GCPU->id;
        o->wait_tid = GCPU->guest_tid;
        o->wait_since_ms = host_now_ns() / 1000000;
    }
    int v0 = -1;
    sem_getvalue(s, &v0);
    uint64_t ev_seq = sem_ev_push(0, A0, 0, v0, 0);   // W: entered, value before
    emu_exec_suspend();
    blocked_call(GCPU);
    int r = 0;
    int blocked = 0;
    for (;;) {
        // sem_timedwait takes an absolute CLOCK_REALTIME deadline (the cond
        // objects use CLOCK_MONOTONIC, which is why they take host_now_ns()).
        // Using the monotonic clock here made every deadline "in the past" and
        // the wait a busy loop at ~1 M iterations/s per thread (round 118, first
        // build: 900 M wakeups in 20 s).
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += BLOCK_SLICE_MS * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        r = sem_timedwait(s, &ts);
        if (r == 0) break;
        if (errno != ETIMEDOUT && errno != EINTR) break;
        // Round 119 census: which semaphore has waits but no posts.
        if (!blocked && GCPU) o->wait_lr = GCPU->lr;
        blocked = 1;
        o->nblocked++;
        {
            // The ring entry is still ours (not overwritten): mark it as a wait
            // that really blocked, even if it never returns.
            sem_ev_lock();
            sem_ev *ev = &g_sem_ev[ev_seq & (SEM_EV_MAX - 1)];
            if (ev->seq == ev_seq) ev->blocked = 1;
            sem_ev_unlock();
        }
        // Round 125: a pending guest signal ends the wait with EINTR. The thread
        // returns to guest code and hook_signal() delivers the signal at its next
        // block boundary - the handler is not run inside this host call any more
        // (round 124: that held the execution lock for the handler's whole life).
        if (blocked_tick(GCPU)) {
            guest_set_errno(EINTR);
            r = -1;
            break;
        }
        // This is the wait that froze thread 2 in round 117 - wake, report who is
        // parked here once, deliver any pending signal, and go on.
        first_sem_block_log(e, A0);
    }
    emu_exec_resume();
    int vret = -1;
    sem_getvalue(s, &vret);   // before a possibly deferred free below
    {
        // Round 133: clear the waiter attribution under the heap lock and free an
        // object whose destroy arrived while we were parked in it.
        int freeit = 0;
        emu_heap_lock(e);
        if (o->waiters > 0) o->waiters--;
        if (o->waiters == 0) {
            o->wait_cpu = 0xffffffffu;
            o->wait_tid = 0;
            if (o->orphan) freeit = 1;
        }
        emu_heap_unlock(e);
        if (freeit) free(o);
    }
    sem_ev_push(1, A0, blocked, vret, r);   // R: returned
    return (uint32_t)r;
}
static uint32_t h_sem_trywait(emu *e) {
    sync_slot *sl = sync_sem_slot(e, A0, 0);
    if (!sl) return 22;
    sync_obj *o = sl->o;
    o->ntry++;
    int r = sem_trywait(&o->s);
    int v = -1;
    sem_getvalue(&o->s, &v);
    sem_ev_push(3, A0, 0, v, r);
    return (uint32_t)r;
}
static uint32_t h_sem_getvalue(emu *e) {
    sem_t *s = sync_sem(e, A0, 0);
    int v = 0;
    if (s) sem_getvalue(s, &v);
    if (A1) *(uint32_t *)(uintptr_t)A1 = (uint32_t)v;
    return 0;
}
static uint32_t h_sem_destroy(emu *e) {
    sync_slot *sl = sync_sem_slot(e, A0, 0);
    if (sl && sl->o) {
        sync_obj *o = sl->o;
        char b1[96];
        int v = -1;
        sem_getvalue(&o->s, &v);
        LOGE("sem census: destroyed %#x [%s] waits=%llu blocked=%llu posts=%llu "
             "try=%llu value=%d waiters=%d init=%#x wait_lr=%#x post_lr=%#x",
             sl->addr, describe_addr(e, sl->addr, b1, sizeof b1),
             (unsigned long long)o->nwait, (unsigned long long)o->nblocked,
             (unsigned long long)o->npost, (unsigned long long)o->ntry,
             v, o->waiters, o->init_lr, o->wait_lr, o->post_lr);
        o->ndestroy++;
    }
    sync_forget(e, A0, 2);
    return 0;
}

static uint32_t h_zero(emu *e) { (void)e; return 0; }
static uint32_t h_gettid(emu *e) {
    (void)e;
    // Round 121: same identity as pthread_self, so a delivery reports the thread
    // it interrupted rather than the host thread that happened to deliver.
    return GCPU ? GCPU->guest_tid : 1u;
}

// ---------------------------------------------------------------------------
// unwinding, atexit, misc runtime
// ---------------------------------------------------------------------------

static uint32_t h_find_exidx(emu *e) {
    uint32_t pc = A0;
    for (int i = 0; i < e->nmods; i++) {
        emu_module *m = &e->mods[i];
        if (!m->used || !m->exidx_addr) continue;
        if (pc >= m->base && pc < m->base + m->span) {
            if (A1) *(uint32_t *)(uintptr_t)A1 = m->exidx_count;
            return m->exidx_addr;
        }
    }
    if (A1) *(uint32_t *)(uintptr_t)A1 = 0;
    return 0;
}

static uint32_t h_atexit(emu *e) { (void)e; return 0; }
static uint32_t h_stack_chk_fail(emu *e) {
    LOGE("__stack_chk_fail: guest stack canary mismatch");
    GCPU->stop = 1;
    return 0;
}
extern uint64_t emu_raise_ignored;

// Mono's fatal-assertion path ends in raise(SIGABRT). Returning 0 made the
// process carry on after a fatal assertion with no trace that it happened, so
// every raise is counted and the fatal ones are logged with their caller.
static uint32_t h_raise(emu *e) {
    int sig = (int)A0;
    char b[96];
    emu_raise_ignored++;
    if (sig == 6 || sig == 11 || sig == 7 || sig == 4 || sig == 8) {
        emu *ee = GCPU ? GCPU->e : 0;
        LOGE("raise(%d) from %s: fatal signal swallowed (ignored #%llu)", sig,
             ee ? describe_addr(ee, GCPU->lr, b, sizeof b) : "?",
             (unsigned long long)emu_raise_ignored);
    }
    return 0;
}

static uint32_t h_abort(emu *e) {
    guest_noreturn(e, "abort", 0);
    return 0;
}
static uint32_t h_setjmp(emu *e) {
    // Should never run: setjmp is a code thunk (see host_code_thunk), because
    // saving the guest's registers has to happen in ARM.
    LOGE("setjmp reached the host handler; the code thunk was not used");
    return 0;
}
static uint32_t h_longjmp(emu *e) {
    LOGE("longjmp reached the host handler; stopping the CPU");
    GCPU->stop = 1;
    return 0;
}
static uint32_t h_btowc(emu *e) { (void)e; return A0; }
static uint32_t h_wctob(emu *e) { (void)e; return A0; }
static uint32_t h_wctype(emu *e) { (void)e; return 0; }
static uint32_t h_iswctype(emu *e) {
    (void)e;
    return iswctype((wint_t)A0, (wctype_t)A1) ? 1 : 0;
}

static uint32_t h_uncompress(emu *e) {
    uLongf dlen = *(uint32_t *)(uintptr_t)A1;
    int r = uncompress((Bytef *)P0, &dlen, (const Bytef *)P2, A3);
    *(uint32_t *)(uintptr_t)A1 = (uint32_t)dlen;
    return (uint32_t)r;
}

static uint32_t h_crc32(emu *e) {
    return (uint32_t)crc32(A0, (const Bytef *)P1, A2);
}

// --- round 114: zlib streams ------------------------------------------------
// libunity's asset loader imports inflateInit2_, inflate and inflateEnd and
// decompresses on a 32-bit ARM z_stream. The host z_stream has 64-bit pointers
// and 64-bit uLong, so the two layouts are translated field by field; the
// struct is never memcpy'd. The guest's zalloc/zfree are never called: the host
// stream uses zlib's own malloc/free defaults and the host state lives in a side
// table, because a host pointer in the guest's `state` field would not be a
// guest address. `state`, `zalloc` and `zfree` are written as 0 into the guest
// struct after init/end - the report says so.
#define GZS_SIZE       0x38   // 14 x 32-bit fields
#define GZS_NEXT_IN    0x00
#define GZS_AVAIL_IN   0x04
#define GZS_TOTAL_IN   0x08
#define GZS_NEXT_OUT   0x0c
#define GZS_AVAIL_OUT  0x10
#define GZS_TOTAL_OUT  0x14
#define GZS_MSG        0x18
#define GZS_STATE      0x1c
#define GZS_ZALLOC     0x20
#define GZS_ZFREE      0x24
#define GZS_OPAQUE     0x28
#define GZS_DATA_TYPE  0x2c
#define GZS_ADLER      0x30
#define GZS_RESERVED   0x34

static uint32_t gzs_get(uint32_t s, uint32_t off) {
    return *(const uint32_t *)(uintptr_t)(s + off);
}
static void gzs_set(uint32_t s, uint32_t off, uint32_t v) {
    *(uint32_t *)(uintptr_t)(s + off) = v;
}

#define GZ_MAX_STREAMS 32
static struct { uint32_t guest; z_stream *host; } gz_streams_[GZ_MAX_STREAMS];
static int gz_streams_n_;
static pthread_mutex_t gz_lock_ = PTHREAD_MUTEX_INITIALIZER;

static uint64_t gz_init_n_, gz_inflate_n_, gz_end_n_;
static uint64_t gz_ok_, gz_end_ret_, gz_buf_, gz_data_, gz_streamerr_, gz_other_;
// Round 134: how long the guest spent inside inflate itself, so the loader's
// rate can be split into "decompression" and "everything else" without guessing.
static uint64_t gz_inflate_ns_, gz_inflate_max_ns_;
static int gz_first_init_, gz_first_inflate_, gz_first_end_, gz_first_err_;
static int gz_no_stream_;

void hostlibc_zlib_stats(uint64_t *v) {
    if (!v) return;
    v[0] = gz_init_n_;
    v[1] = gz_inflate_n_;
    v[2] = gz_end_n_;
    v[3] = gz_ok_;
    v[4] = gz_end_ret_;
    v[5] = gz_buf_;
    v[6] = gz_data_;
    v[7] = gz_streamerr_;
    v[8] = gz_other_;
    v[9] = gz_inflate_ns_;
    v[10] = gz_inflate_max_ns_;
}

static z_stream *gz_find(uint32_t guest) {
    for (int i = 0; i < gz_streams_n_; i++)
        if (gz_streams_[i].guest == guest) return gz_streams_[i].host;
    return 0;
}

static int gz_add(uint32_t guest, z_stream *h) {
    if (gz_streams_n_ >= GZ_MAX_STREAMS) return 0;
    gz_streams_[gz_streams_n_].guest = guest;
    gz_streams_[gz_streams_n_].host = h;
    gz_streams_n_++;
    return 1;
}

static z_stream *gz_remove(uint32_t guest) {
    for (int i = 0; i < gz_streams_n_; i++) {
        if (gz_streams_[i].guest == guest) {
            z_stream *h = gz_streams_[i].host;
            gz_streams_[i] = gz_streams_[--gz_streams_n_];
            return h;
        }
    }
    return 0;
}

static uint32_t h_inflateInit2(emu *e) {
    (void)e;
    uint32_t strm = A0;
    int windowBits = I1;
    uint32_t gver = A2, gsize = A3;
    if (!guest_range_ok(strm, GZS_SIZE)) {
        LOGE("inflateInit2_: z_stream %#x is not guest memory", strm);
        return (uint32_t)Z_STREAM_ERROR;
    }
    gz_init_n_++;
    z_stream *hs = (z_stream *)calloc(1, sizeof *hs);
    if (!hs) return (uint32_t)Z_MEM_ERROR;
    // The host zlib compares `version` and `stream_size` against its own build:
    // the guest's stream_size is 56 (32-bit z_stream), the host's is 112, so
    // the host call must get ZLIB_VERSION and sizeof(host z_stream).
    int r = inflateInit2_(hs, windowBits, ZLIB_VERSION, (int)sizeof(z_stream));
    if (r == Z_OK) {
        pthread_mutex_lock(&gz_lock_);
        z_stream *old = gz_find(strm);
        if (old) {
            inflateEnd(old);
            free(old);
        }
        int added = gz_add(strm, hs);
        pthread_mutex_unlock(&gz_lock_);
        if (!added) {
            LOGE("inflateInit2_: no slot for z_stream %#x", strm);
            inflateEnd(hs);
            free(hs);
            return (uint32_t)Z_MEM_ERROR;
        }
        gzs_set(strm, GZS_TOTAL_IN, 0);
        gzs_set(strm, GZS_TOTAL_OUT, 0);
        gzs_set(strm, GZS_MSG, 0);
        gzs_set(strm, GZS_DATA_TYPE, 0);
        gzs_set(strm, GZS_ADLER, 0);
    } else {
        free(hs);
    }
    // The host state is private; the guest cannot reach host memory through
    // these three fields.
    gzs_set(strm, GZS_STATE, 0);
    gzs_set(strm, GZS_ZALLOC, 0);
    gzs_set(strm, GZS_ZFREE, 0);
    gzs_set(strm, GZS_OPAQUE, 0);
    if (!gz_first_init_) {
        gz_first_init_ = 1;
        char vb[24] = "?";
        if (guest_str_ok(gver))
            snprintf(vb, sizeof vb, "%.20s", (const char *)(uintptr_t)gver);
        LOGE("zlib inflateInit2_ #1: strm=%#x windowBits=%d guest_version=\"%s\" "
             "guest_stream_size=%u host_version=%s host_size=%u ret=%d",
             strm, windowBits, vb, gsize, ZLIB_VERSION,
             (unsigned)sizeof(z_stream), r);
    }
    return (uint32_t)r;
}

static uint32_t h_inflate(emu *e) {
    (void)e;
    uint32_t strm = A0;
    int flush = I1;
    gz_inflate_n_++;
    if (!guest_range_ok(strm, GZS_SIZE)) return (uint32_t)Z_STREAM_ERROR;
    pthread_mutex_lock(&gz_lock_);
    z_stream *hs = gz_find(strm);
    pthread_mutex_unlock(&gz_lock_);
    if (!hs) {
        if (!gz_no_stream_) {
            gz_no_stream_ = 1;
            LOGE("zlib inflate: no host stream for z_stream %#x", strm);
        }
        return (uint32_t)Z_STREAM_ERROR;
    }
    uint32_t in = gzs_get(strm, GZS_NEXT_IN), ain = gzs_get(strm, GZS_AVAIL_IN);
    uint32_t out = gzs_get(strm, GZS_NEXT_OUT), aout = gzs_get(strm, GZS_AVAIL_OUT);
    if ((ain && !guest_range_ok(in, ain)) || (aout && !guest_range_ok(out, aout))) {
        LOGE("zlib inflate: buffer outside the arena (in=%#x/%u out=%#x/%u)", in,
             ain, out, aout);
        return (uint32_t)Z_STREAM_ERROR;
    }
    hs->next_in = (Bytef *)(uintptr_t)in;
    hs->avail_in = ain;
    hs->next_out = (Bytef *)(uintptr_t)out;
    hs->avail_out = aout;
    int64_t zt0 = io_now_ns();
    int r = inflate(hs, flush);
    {
        // Round 134: the guest's time inside inflate, separate from the file layer.
        uint64_t zdt = (uint64_t)(io_now_ns() - zt0);
        gz_inflate_ns_ += zdt;
        if (zdt > gz_inflate_max_ns_) gz_inflate_max_ns_ = zdt;
    }
    gzs_set(strm, GZS_NEXT_IN, (uint32_t)(uintptr_t)hs->next_in);
    gzs_set(strm, GZS_AVAIL_IN, hs->avail_in);
    gzs_set(strm, GZS_TOTAL_IN, (uint32_t)hs->total_in);
    gzs_set(strm, GZS_NEXT_OUT, (uint32_t)(uintptr_t)hs->next_out);
    gzs_set(strm, GZS_AVAIL_OUT, hs->avail_out);
    gzs_set(strm, GZS_TOTAL_OUT, (uint32_t)hs->total_out);
    // msg is a host string; the guest gets 0 rather than a pointer it cannot
    // dereference.
    gzs_set(strm, GZS_MSG, 0);
    gzs_set(strm, GZS_DATA_TYPE, (uint32_t)hs->data_type);
    gzs_set(strm, GZS_ADLER, (uint32_t)hs->adler);
    switch (r) {
    case Z_OK: gz_ok_++; break;
    case Z_STREAM_END: gz_end_ret_++; break;
    case Z_BUF_ERROR: gz_buf_++; break;
    case Z_DATA_ERROR: gz_data_++; break;
    case Z_STREAM_ERROR: gz_streamerr_++; break;
    default: gz_other_++; break;
    }
    if (!gz_first_inflate_) {
        gz_first_inflate_ = 1;
        LOGE("zlib inflate #1: strm=%#x flush=%d in=%#x/%u out=%#x/%u ret=%d "
             "-> avail_in=%u avail_out=%u total_in=%llu total_out=%llu "
             "data_type=%d",
             strm, flush, in, ain, out, aout, r, hs->avail_in, hs->avail_out,
             (unsigned long long)hs->total_in, (unsigned long long)hs->total_out,
             hs->data_type);
    }
    if (r != Z_OK && r != Z_STREAM_END && !gz_first_err_) {
        gz_first_err_ = 1;
        LOGE("zlib inflate first error: strm=%#x flush=%d avail_in=%u "
             "avail_out=%u ret=%d msg=\"%s\"",
             strm, flush, hs->avail_in, hs->avail_out, r,
             hs->msg ? hs->msg : "?");
    }
    return (uint32_t)r;
}

static uint32_t h_inflateEnd(emu *e) {
    (void)e;
    uint32_t strm = A0;
    gz_end_n_++;
    if (!guest_range_ok(strm, GZS_SIZE)) return (uint32_t)Z_STREAM_ERROR;
    pthread_mutex_lock(&gz_lock_);
    z_stream *hs = gz_remove(strm);
    pthread_mutex_unlock(&gz_lock_);
    if (!hs) {
        if (!gz_first_end_) {
            gz_first_end_ = 1;
            LOGE("zlib inflateEnd #1: no host stream for z_stream %#x", strm);
        }
        return (uint32_t)Z_STREAM_ERROR;
    }
    int r = inflateEnd(hs);
    gzs_set(strm, GZS_STATE, 0);
    gzs_set(strm, GZS_ZALLOC, 0);
    gzs_set(strm, GZS_ZFREE, 0);
    gzs_set(strm, GZS_OPAQUE, 0);
    free(hs);
    if (!gz_first_end_) {
        gz_first_end_ = 1;
        LOGE("zlib inflateEnd #1: strm=%#x ret=%d", strm, r);
    }
    return (uint32_t)r;
}

// ---------------------------------------------------------------------------
// round 138: sockets and name resolution
//
// The game starts a local HTTP server during boot (TekkenOffline.Http.Start ->
// TcpListener -> Socket..ctor). Every entry point below was a `h_retm1` stub
// before this round, so socket() returned -1 without touching errno and the
// guest reported a stale "Connection refused" (errno 111 left over from an
// earlier call); getaddrinfo/gethostbyname/inet_* were stubs as well.
//
// The implementation is the host's own BSD sockets. A guest fd is the host fd:
// the file layer already passes host numbering straight through, so both
// families share one table and close()/fcntl()/poll() work on a socket without
// any translation. Every failure publishes the *host's* errno in this CPU's
// errno cell (h_errno() -> guest_errno_cell()) immediately after the failing
// call, never a stale value.
//
// A call that can block (accept/connect/recv/recvfrom/send/sendto and the DNS
// lookups) must not hold the execution lock while it waits: round 136 measured
// that defect (the collector deadlocked behind a host call). The waits are 20 ms
// poll slices with the lock released, exactly like h_nanosleep/h_sem_wait; a
// pending guest signal ends the wait with EINTR and the guest reaches a block
// boundary where hook_signal() delivers it (round 125). The syscall itself runs
// with the lock released too.
// ---------------------------------------------------------------------------

enum {
    SK_SOCKET = 0, SK_BIND, SK_LISTEN, SK_ACCEPT, SK_CONNECT, SK_SEND, SK_RECV,
    SK_SENDTO, SK_RECVFROM, SK_SETSOCKOPT, SK_GETSOCKOPT, SK_GETSOCKNAME,
    SK_GETPEERNAME, SK_SHUTDOWN, SK_COUNT
};
static const char *const sk_names[SK_COUNT] = {
    "socket", "bind", "listen", "accept", "connect", "send", "recv",
    "sendto", "recvfrom", "setsockopt", "getsockopt", "getsockname",
    "getpeername", "shutdown"
};
// Per-entry-point calls/ok and a small errno histogram (the tuple the round
// report asks for: ok/errno per call, not just a total).
typedef struct {
    uint64_t calls, ok;
    struct { int err; uint64_t n; } hist[6];
    int nhist;
    uint64_t logged_call, logged_err;
} sk_stat;
static sk_stat sk_st[SK_COUNT];
static uint64_t sk_hist_overflow_, sk_bytes_out_, sk_bytes_in_;
static uint64_t gi_calls_, gi_ok_, gi_fail_, gi_entries_, gi_unsupported_;
static uint64_t gf_calls_, gf_nodes_;
static uint64_t gh_calls_, gh_ok_;
static uint64_t gn_calls_, gn_ok_;
static uint64_t ip_calls_, ip_ok_;
static uint64_t qs_calls_, qs_cmp_, qs_elems_, qs_bad_;

static void sk_note(int op, int ok, int err) {
    sk_stat *s = &sk_st[op];
    __sync_fetch_and_add(&s->calls, 1);
    if (ok) { __sync_fetch_and_add(&s->ok, 1); return; }
    for (int i = 0; i < 6 && i < s->nhist; i++) {
        if (s->hist[i].err == err) {
            __sync_fetch_and_add(&s->hist[i].n, 1);
            return;
        }
    }
    int i = __sync_fetch_and_add(&s->nhist, 1);
    if (i < 6) {
        s->hist[i].err = err;
        s->hist[i].n = 1;
    } else {
        __sync_fetch_and_add(&sk_hist_overflow_, 1);
    }
}
static int sk_log_call(int op) {
    return __sync_fetch_and_add(&sk_st[op].logged_call, 1) < 24;
}
static int sk_log_err(int op) {
    return __sync_fetch_and_add(&sk_st[op].logged_err, 1) < 8;
}
// The DNS/address entry points log their first few calls through this counter,
// not through a socket entry point's (which would suppress that entry point's
// own address lines).
static uint64_t misc_log_;
static int misc_log_call(void) {
    return __sync_fetch_and_add(&misc_log_, 1) < 24;
}
static _Thread_local char sk_lr_buf[128];
static const char *sk_lr(emu *e) {
    return describe_addr(e, GCPU ? GCPU->lr : 0, sk_lr_buf, sizeof sk_lr_buf);
}

// printf one sockaddr (guest or host layout - they are the same on Linux:
// 2-byte family, 2-byte port, then the address).
static const char *sk_addr_str(const struct sockaddr *sa, socklen_t len,
                               char *buf, size_t cap) {
    if (!sa || len < 2) {
        snprintf(buf, cap, "?");
        return buf;
    }
    if (sa->sa_family == AF_INET && len >= (socklen_t)sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)sa;
        char ip[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &a->sin_addr, ip, sizeof ip);
        snprintf(buf, cap, "%s:%u", ip, (unsigned)ntohs(a->sin_port));
    } else if (sa->sa_family == AF_INET6 &&
               len >= (socklen_t)sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)sa;
        char ip[INET6_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof ip);
        snprintf(buf, cap, "[%s]:%u", ip, (unsigned)ntohs(a->sin6_port));
    } else {
        snprintf(buf, cap, "family=%u len=%u", (unsigned)sa->sa_family,
                 (unsigned)len);
    }
    return buf;
}

// Guest sockaddr -> host storage. addrlen is the guest socklen_t (32-bit).
static int sk_addr_in(uint32_t g, uint32_t glen, struct sockaddr_storage *ss,
                      socklen_t *sl) {
    memset(ss, 0, sizeof *ss);
    if (!g || glen < 2) { guest_set_errno(EINVAL); return -1; }
    if (glen > sizeof *ss || !guest_range_ok(g, glen)) {
        guest_set_errno(EFAULT);
        return -1;
    }
    memcpy(ss, (const void *)(uintptr_t)g, glen);
    *sl = (socklen_t)glen;
    return 0;
}

// Host sockaddr -> guest (addr, *addrlen). Like the kernel: copy at most the
// caller's length and write the real length back.
static void sk_addr_out(uint32_t g, uint32_t lp, const struct sockaddr *sa,
                        socklen_t sl) {
    if (!g || !lp || !guest_range_ok(lp, 4)) return;
    uint32_t want = 0;
    memcpy(&want, (const void *)(uintptr_t)lp, 4);
    uint32_t n = (uint32_t)sl < want ? (uint32_t)sl : want;
    if (n && guest_range_ok(g, n)) memcpy((void *)(uintptr_t)g, sa, n);
    memcpy((void *)(uintptr_t)lp, &n, 4);
}

static int sk_is_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL);
    return fl >= 0 && (fl & O_NONBLOCK) != 0;
}

// 1 = ready, 0 = a pending guest signal ended the wait with EINTR published,
// -1 = poll failed (host errno published). The lock is released for the wait.
static int sk_wait(int fd, short events) {
    if (fd < 0) { guest_set_errno(EBADF); return -1; }
    emu_exec_suspend();
    blocked_call(GCPU);
    int r = -1;
    for (;;) {
        struct pollfd p;
        p.fd = fd;
        p.events = events;
        p.revents = 0;
        int pr = poll(&p, 1, BLOCK_SLICE_MS);
        if (pr > 0) { r = 1; break; }
        if (pr == 0 || errno == EINTR) {
            if (blocked_tick(GCPU)) {
                guest_set_errno(EINTR);
                r = 0;
                break;
            }
            continue;
        }
        guest_errno_from_host();
        r = -1;
        break;
    }
    emu_exec_resume();
    return r;
}

// --- round 155: the response path's two measurable halves --------------------
//
// The client's HTTP request is served by the guest's *own* in-process server
// (TekkenOffline's HttpListener, a Mono icall at libmono+0x2812fc). That server
// reads the request one byte at a time, and every one of those reads is a
// blocking syscall: the shim used to drop the execution lock for it and take it
// back, which hands the lock to any of the ~50 other guest threads and makes the
// caller wait for whatever they run. The fix for that is sk_ready() below; the
// measurement is a per-connection summary (accept -> first byte in -> last byte
// in -> first byte out -> last byte out, plus the execution-lock wait this CPU
// paid inside that window), printed when the connection is shut down or closed.
// Together with the bridge's own enter/exit lines this says exactly where the
// seconds between "guest sends the request" and "guest gets downloadCallback" go.
#define SK_CONN_MAX 8
typedef struct {
    int used;                 // occupied slot
    int fd;                   // the accepted socket
    int lfd;                  // the listening socket it came from
    int64_t t_open;           // accept() returned
    int64_t t_in_first, t_in_last;
    int64_t t_out_first, t_out_last;
    uint64_t n_in, bytes_in, n_out, bytes_out;
    uint64_t lock_ns0, lock_n0;   // this CPU's exec-wait counters at accept
    uint32_t owner;           // CPU id that accepted it
} sk_conn;
static sk_conn sk_conn_[SK_CONN_MAX];
static pthread_mutex_t sk_conn_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t sk_conn_done_;    // connections summarised so far

static int64_t sk_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static void sk_conn_opened(int lfd, int fd) {
    pthread_mutex_lock(&sk_conn_lock);
    int slot = -1;
    for (int i = 0; i < SK_CONN_MAX; i++)
        if (!sk_conn_[i].used) { slot = i; break; }
    if (slot >= 0) {
        sk_conn *c = &sk_conn_[slot];
        memset(c, 0, sizeof *c);
        c->used = 1;
        c->fd = fd;
        c->lfd = lfd;
        c->t_open = sk_now_ns();
        c->owner = GCPU ? GCPU->id : 0;
        if (GCPU) { c->lock_ns0 = GCPU->exec_wait_ns; c->lock_n0 = GCPU->exec_wait_n; }
        sk_conn_live_++;
    }
    pthread_mutex_unlock(&sk_conn_lock);
}

// Records one data byte-count on a tracked connection. `out` is 1 for send.
static void sk_conn_io(int fd, int out, ssize_t n) {
    int64_t t = sk_now_ns();
    pthread_mutex_lock(&sk_conn_lock);
    for (int i = 0; i < SK_CONN_MAX; i++) {
        sk_conn *c = &sk_conn_[i];
        if (!c->used || c->fd != fd) continue;
        if (out) {
            if (!c->t_out_first) c->t_out_first = t;
            c->t_out_last = t;
            c->n_out++;
            if (n > 0) c->bytes_out += (uint64_t)n;
        } else {
            if (!c->t_in_first) c->t_in_first = t;
            c->t_in_last = t;
            c->n_in++;
            if (n > 0) c->bytes_in += (uint64_t)n;
        }
        break;
    }
    pthread_mutex_unlock(&sk_conn_lock);
}

// Prints the one line per connection and frees the slot. `why` names the end
// (shutdown or close).
static void sk_conn_finished(int fd, const char *why) {
    sk_conn c;
    int found = 0;
    pthread_mutex_lock(&sk_conn_lock);
    for (int i = 0; i < SK_CONN_MAX; i++) {
        if (sk_conn_[i].used && sk_conn_[i].fd == fd) {
            c = sk_conn_[i];
            sk_conn_[i].used = 0;
            found = 1;
            break;
        }
    }
    if (found) sk_conn_done_++;
    if (found && sk_conn_live_ > 0) sk_conn_live_--;
    pthread_mutex_unlock(&sk_conn_lock);
    if (!found) return;
    int64_t now = sk_now_ns();
    uint64_t lock_ns = 0, lock_n = 0;
    if (GCPU && GCPU->id == c.owner) {
        lock_ns = GCPU->exec_wait_ns - c.lock_ns0;
        lock_n = GCPU->exec_wait_n - c.lock_n0;
    }
    LOGE("resp: conn fd=%d (listen %d, %s) live=%lld ms | in %llu bytes in %llu "
         "recv, accept->first=%lld ms, first->last=%lld ms | out %llu bytes in "
         "%llu send, last-in->first-out=%lld ms, first->last=%lld ms | "
         "exec-lock wait in this window=%lld ms in %llu acquisitions",
         c.fd, c.lfd, why, (long long)((now - c.t_open) / 1000000),
         (unsigned long long)c.bytes_in, (unsigned long long)c.n_in,
         c.t_in_first ? (long long)((c.t_in_first - c.t_open) / 1000000) : -1LL,
         c.t_in_last ? (long long)((c.t_in_last - c.t_in_first) / 1000000) : -1LL,
         (unsigned long long)c.bytes_out, (unsigned long long)c.n_out,
         (c.t_out_first && c.t_in_last)
             ? (long long)((c.t_out_first - c.t_in_last) / 1000000) : -1LL,
         (c.t_out_last ? (long long)((c.t_out_last - c.t_out_first) / 1000000)
                       : -1LL),
         (long long)(lock_ns / 1000000ULL), (unsigned long long)lock_n);
}

// Round 155: is this fd already ready for `events`? If it is, the guest's syscall
// cannot block, so it must not drop the execution lock: dropping it lets another
// guest thread take the one engine and run for a whole stretch, which is how a
// single-byte socket read ends up costing milliseconds. A 0-timeout poll cannot
// block, so this runs with the lock held.
static int sk_ready(int fd, short events) {
    if (fd < 0) return 0;
    struct pollfd p;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    int r = poll(&p, 1, 0);
    return r > 0;
}

static uint32_t h_socket(emu *e) {
    int fd = socket(I0, I1, I2);
    if (fd < 0) {
        int er = errno;
        guest_set_errno(er);
        sk_note(SK_SOCKET, 0, er);
        if (sk_log_err(SK_SOCKET))
            LOGE("sockets: socket(%d, %d, %d) FAILED errno=%d (%s) [%s]", I0, I1,
                 I2, er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
    sk_note(SK_SOCKET, 1, 0);
    if (sk_log_call(SK_SOCKET))
        LOGE("sockets: socket(%d, %d, %d) -> fd %d [%s]", I0, I1, I2, fd,
             sk_lr(e));
    return (uint32_t)fd;
}

static uint32_t h_bind(emu *e) {
    int fd = I0;
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    char ab[128] = "?";
    if (!A1 || sk_addr_in(A1, A2, &ss, &sl) != 0) {
        int er = A1 ? EFAULT : EINVAL;
        guest_set_errno(er);
        sk_note(SK_BIND, 0, er);
        if (sk_log_err(SK_BIND))
            LOGE("sockets: bind(fd=%d, addr=%#x, len=%u) FAILED errno=%d (%s) "
                 "[%s]", fd, A1, A2, er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
    sk_addr_str((const struct sockaddr *)&ss, sl, ab, sizeof ab);
    int r, er = 0;
    emu_exec_suspend();
    r = bind(fd, (const struct sockaddr *)&ss, sl);
    if (r < 0) er = errno;
    emu_exec_resume();
    if (r == 0) {
        sk_note(SK_BIND, 1, 0);
        if (sk_log_call(SK_BIND))
            LOGE("sockets: bind(fd=%d, %s) -> 0 [%s]", fd, ab, sk_lr(e));
        return 0;
    }
    guest_set_errno(er);
    sk_note(SK_BIND, 0, er);
    if (sk_log_err(SK_BIND))
        LOGE("sockets: bind(fd=%d, %s) FAILED errno=%d (%s) [%s]", fd, ab, er,
             strerror(er), sk_lr(e));
    return (uint32_t)-1;
}

static uint32_t h_listen(emu *e) {
    int r = listen(I0, I1);
    if (r < 0) {
        int er = errno;
        guest_set_errno(er);
        sk_note(SK_LISTEN, 0, er);
        if (sk_log_err(SK_LISTEN))
            LOGE("sockets: listen(fd=%d, backlog=%d) FAILED errno=%d (%s) [%s]",
                 I0, I1, er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
    sk_note(SK_LISTEN, 1, 0);
    if (sk_log_call(SK_LISTEN))
        LOGE("sockets: listen(fd=%d, backlog=%d) -> 0 [%s]", I0, I1, sk_lr(e));
    return 0;
}

// The blocking accept. The address output parameters are written only after the
// host call, from the host's own sockaddr (same layout as bionic's).
static uint32_t h_accept(emu *e) {
    int fd = I0;
    uint32_t ap = A1, lp = A2;
    int log_this = sk_log_call(SK_ACCEPT);
    if (log_this)
        LOGE("sockets: accept(fd=%d, addr=%#x, addrlen=%#x) [%s]", fd, ap, lp,
             sk_lr(e));
    if (ap && !lp) {
        guest_set_errno(EFAULT);
        sk_note(SK_ACCEPT, 0, EFAULT);
        return (uint32_t)-1;
    }
    int nb = sk_is_nonblock(fd);
    int locked = 0;   // round 155: 1 = the lock was released for this call
    for (;;) {
        if (!nb) {
            // Round 155: a connection already in the backlog must not make this
            // call drop the execution lock (see sk_ready()).
            if (sk_ready(fd, POLLIN)) {
                locked = 0;
            } else {
                int w = sk_wait(fd, POLLIN);
                if (w <= 0) {
                    int er = w == 0 ? EINTR : errno;
                    sk_note(SK_ACCEPT, 0, er);
                    return (uint32_t)-1;
                }
                locked = 1;
            }
        }
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        int nfd, er = 0;
        if (locked) emu_exec_suspend();
        nfd = accept(fd, ap ? (struct sockaddr *)&ss : NULL, ap ? &sl : NULL);
        if (nfd < 0) er = errno;
        if (locked) emu_exec_resume();
        if (nfd >= 0) {
            char ab[128] = "-";
            if (ap) {
                sk_addr_out(ap, lp, (const struct sockaddr *)&ss, sl);
                sk_addr_str((const struct sockaddr *)&ss, sl, ab, sizeof ab);
            }
            sk_note(SK_ACCEPT, 1, 0);
            sk_conn_opened(fd, nfd);
            if (log_this)
                LOGE("sockets: accept(fd=%d) -> fd=%d from %s [%s]", fd, nfd, ab,
                     sk_lr(e));
            return (uint32_t)nfd;
        }
        if (!nb && (er == EAGAIN || er == EWOULDBLOCK)) continue;
        guest_set_errno(er);
        sk_note(SK_ACCEPT, 0, er);
        if (sk_log_err(SK_ACCEPT))
            LOGE("sockets: accept(fd=%d) FAILED errno=%d (%s) [%s]", fd, er,
                 strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
}

// accept4 is not imported by any guest library today, but the family is said to
// be complete: same accept plus the two flags bionic maps to fcntl.
static uint32_t h_accept4(emu *e) {
    uint32_t flags = A3;
    uint32_t r = h_accept(e);
    if ((int32_t)r >= 0) {
        if (flags & SOCK_CLOEXEC) fcntl((int)r, F_SETFD, FD_CLOEXEC);
        if (flags & SOCK_NONBLOCK) {
            int fl = fcntl((int)r, F_GETFL);
            if (fl >= 0) fcntl((int)r, F_SETFL, fl | O_NONBLOCK);
        }
    }
    return r;
}

// connect: a blocking connect is emulated with O_NONBLOCK for the duration, so
// the wait can be sliced and a pending guest signal can end it with EINTR (the
// connection then continues in the background, which is what a real blocking
// connect does on EINTR). A socket the guest made non-blocking gets the plain
// non-blocking answer, EINPROGRESS included.
static uint32_t h_connect(emu *e) {
    int fd = I0;
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    char ab[128] = "?";
    if (!A1 || sk_addr_in(A1, A2, &ss, &sl) != 0) {
        int er = A1 ? EFAULT : EINVAL;
        guest_set_errno(er);
        sk_note(SK_CONNECT, 0, er);
        if (sk_log_err(SK_CONNECT))
            LOGE("sockets: connect(fd=%d, addr=%#x, len=%u) FAILED errno=%d (%s) "
                 "[%s]", fd, A1, A2, er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
    sk_addr_str((const struct sockaddr *)&ss, sl, ab, sizeof ab);
    int log_this = sk_log_call(SK_CONNECT);
    if (log_this)
        LOGE("sockets: connect(fd=%d, %s) [%s]", fd, ab, sk_lr(e));
    int nb = sk_is_nonblock(fd);
    int saved_fl = -1;
    if (!nb) {
        saved_fl = fcntl(fd, F_GETFL);
        if (saved_fl >= 0) fcntl(fd, F_SETFL, saved_fl | O_NONBLOCK);
    }
    int r, er = 0;
    emu_exec_suspend();
    r = connect(fd, (const struct sockaddr *)&ss, sl);
    if (r < 0) er = errno;
    emu_exec_resume();
    if (r == 0) {
        if (saved_fl >= 0) fcntl(fd, F_SETFL, saved_fl);
        sk_note(SK_CONNECT, 1, 0);
        if (log_this) LOGE("sockets: connect(fd=%d, %s) -> 0 [%s]", fd, ab, sk_lr(e));
        return 0;
    }
    if (nb || er != EINPROGRESS) {
        if (saved_fl >= 0) fcntl(fd, F_SETFL, saved_fl);
        guest_set_errno(er);
        sk_note(SK_CONNECT, 0, er);
        if (sk_log_err(SK_CONNECT))
            LOGE("sockets: connect(fd=%d, %s) FAILED errno=%d (%s) [%s]", fd, ab,
                 er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
    for (;;) {
        int w = sk_wait(fd, POLLOUT);
        if (w <= 0) {
            if (saved_fl >= 0) fcntl(fd, F_SETFL, saved_fl);
            int e2 = w == 0 ? EINTR : errno;
            sk_note(SK_CONNECT, 0, e2);
            if (sk_log_err(SK_CONNECT))
                LOGE("sockets: connect(fd=%d, %s) ended errno=%d (%s) [%s]", fd,
                     ab, e2, strerror(e2), sk_lr(e));
            return (uint32_t)-1;
        }
        int soerr = 0;
        socklen_t olen = sizeof soerr;
        emu_exec_suspend();
        int gr = getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &olen);
        int ge = errno;
        emu_exec_resume();
        if (gr < 0) {
            if (saved_fl >= 0) fcntl(fd, F_SETFL, saved_fl);
            guest_set_errno(ge);
            sk_note(SK_CONNECT, 0, ge);
            return (uint32_t)-1;
        }
        if (soerr == 0) {
            if (saved_fl >= 0) fcntl(fd, F_SETFL, saved_fl);
            sk_note(SK_CONNECT, 1, 0);
            if (log_this)
                LOGE("sockets: connect(fd=%d, %s) -> 0 (after waiting) [%s]", fd,
                     ab, sk_lr(e));
            return 0;
        }
        if (soerr == EINPROGRESS || soerr == EALREADY) continue;
        if (saved_fl >= 0) fcntl(fd, F_SETFL, saved_fl);
        guest_set_errno(soerr);
        sk_note(SK_CONNECT, 0, soerr);
        if (sk_log_err(SK_CONNECT))
            LOGE("sockets: connect(fd=%d, %s) FAILED errno=%d (%s) [%s]", fd, ab,
                 soerr, strerror(soerr), sk_lr(e));
        return (uint32_t)-1;
    }
}

static uint32_t h_send(emu *e) {
    int fd = I0;
    uint32_t buf = A1, len = A2;
    int flags = I3;
    int log_this = sk_log_call(SK_SEND);
    if (log_this)
        LOGE("sockets: send(fd=%d, buf=%#x, len=%u, flags=%#x) [%s]", fd, buf,
             len, flags, sk_lr(e));
    if (len && !guest_range_ok(buf, len)) {
        guest_set_errno(EFAULT);
        sk_note(SK_SEND, 0, EFAULT);
        if (sk_log_err(SK_SEND))
            LOGE("sockets: send(fd=%d, buf=%#x, len=%u) FAILED errno=%d (EFAULT) "
                 "[%s]", fd, buf, len, EFAULT, sk_lr(e));
        return (uint32_t)-1;
    }
    int nb = sk_is_nonblock(fd);
    int locked = 0;   // round 155: 1 = the lock was released for this call
    for (;;) {
        if (!nb) {
            // Round 155: see sk_ready() - a writable socket never blocks, so the
            // execution lock stays held.
            if (sk_ready(fd, POLLOUT)) {
                locked = 0;
            } else {
                int w = sk_wait(fd, POLLOUT);
                if (w <= 0) {
                    int er = w == 0 ? EINTR : errno;
                    sk_note(SK_SEND, 0, er);
                    return (uint32_t)-1;
                }
                locked = 1;
            }
        }
        ssize_t n;
        int er = 0;
        if (locked) emu_exec_suspend();
        // MSG_NOSIGNAL: a peer that closed must give the guest EPIPE (which is
        // what bionic reports), not kill the host process with SIGPIPE.
        n = send(fd, (const void *)(uintptr_t)buf, len, flags | MSG_NOSIGNAL);
        if (n < 0) er = errno;
        if (locked) emu_exec_resume();
        if (n >= 0) {
            __sync_fetch_and_add(&sk_bytes_out_, (uint64_t)n);
            sk_note(SK_SEND, 1, 0);
            sk_conn_io(fd, 1, n);
            if (log_this)
                LOGE("sockets: send(fd=%d, %u bytes) -> %d [%s]", fd, len, (int)n,
                     sk_lr(e));
            // Round 276: our own offline server's HTTP response bodies were invisible, which
            // blocked a whole round (round 275). Log the first 512 bytes of any send that looks
            // like a PlayFab/CloudScript JSON body, once per request. Host-side only, no guest
            // change, and it stays.
            {
                const char *p = (const char *)(uintptr_t)buf;
                uint32_t scan = len < 4096 ? len : 4096;
                int hit = 0;
                for (uint32_t i = 0; i + 12 <= scan; i++) {
                    if (memcmp(p + i, "FunctionResult", 14) == 0 ||
                        memcmp(p + i, "ExecutionResul", 14) == 0) { hit = 1; break; }
                }
                if (hit) {
                    uint32_t show = len < 512 ? len : 512;
                    char line[560];
                    uint32_t w = 0;
                    for (uint32_t i = 0; i < show && w < sizeof line - 1; i++) {
                        unsigned char c = (unsigned char)p[i];
                        line[w++] = (c >= 32 && c < 127) ? (char)c : '.';
                    }
                    line[w] = 0;
                    LOGE("sockets: RESPONSE-BODY fd=%d len=%u: %s", fd, len, line);
                }
            }
            return (uint32_t)n;
        }
        if (!nb && (er == EAGAIN || er == EWOULDBLOCK)) continue;
        guest_set_errno(er);
        sk_note(SK_SEND, 0, er);
        if (sk_log_err(SK_SEND))
            LOGE("sockets: send(fd=%d, len=%u) FAILED errno=%d (%s) [%s]", fd, len,
                 er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
}

static uint32_t h_recv(emu *e) {
    int fd = I0;
    uint32_t buf = A1, len = A2;
    int flags = I3;
    int log_this = sk_log_call(SK_RECV);
    if (log_this)
        LOGE("sockets: recv(fd=%d, buf=%#x, len=%u, flags=%#x) [%s]", fd, buf,
             len, flags, sk_lr(e));
    if (len && !guest_range_ok(buf, len)) {
        guest_set_errno(EFAULT);
        sk_note(SK_RECV, 0, EFAULT);
        if (sk_log_err(SK_RECV))
            LOGE("sockets: recv(fd=%d, buf=%#x, len=%u) FAILED errno=%d (EFAULT) "
                 "[%s]", fd, buf, len, EFAULT, sk_lr(e));
        return (uint32_t)-1;
    }
    int nb = sk_is_nonblock(fd);
    int locked = 0;   // round 155: 1 = the lock was released for this call
    for (;;) {
        if (!nb) {
            // Round 155: see sk_ready(). The offline server reads its request one
            // byte at a time; with the lock dropped for every byte, each byte cost
            // whatever another guest thread did in between.
            if (sk_ready(fd, POLLIN)) {
                locked = 0;
            } else {
                int w = sk_wait(fd, POLLIN);
                if (w <= 0) {
                    int er = w == 0 ? EINTR : errno;
                    sk_note(SK_RECV, 0, er);
                    return (uint32_t)-1;
                }
                locked = 1;
            }
        }
        ssize_t n;
        int er = 0;
        if (locked) emu_exec_suspend();
        n = recv(fd, (void *)(uintptr_t)buf, len, flags);
        if (n < 0) er = errno;
        if (locked) emu_exec_resume();
        if (n >= 0) {
            __sync_fetch_and_add(&sk_bytes_in_, (uint64_t)n);
            sk_note(SK_RECV, 1, 0);
            sk_conn_io(fd, 0, n);
            if (log_this)
                LOGE("sockets: recv(fd=%d, want=%u) -> %d [%s]", fd, len, (int)n,
                     sk_lr(e));
            return (uint32_t)n;
        }
        if (!nb && (er == EAGAIN || er == EWOULDBLOCK)) continue;
        guest_set_errno(er);
        sk_note(SK_RECV, 0, er);
        if (sk_log_err(SK_RECV))
            LOGE("sockets: recv(fd=%d, len=%u) FAILED errno=%d (%s) [%s]", fd, len,
                 er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
}

static uint32_t h_sendto(emu *e) {
    int fd = I0;
    uint32_t buf = A1, len = A2;
    int flags = I3;
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    char ab[128] = "-";
    if (A4) {
        if (sk_addr_in(A4, A5, &ss, &sl) != 0) {
            guest_set_errno(EFAULT);
            sk_note(SK_SENDTO, 0, EFAULT);
            return (uint32_t)-1;
        }
        sk_addr_str((const struct sockaddr *)&ss, sl, ab, sizeof ab);
    }
    if (len && !guest_range_ok(buf, len)) {
        guest_set_errno(EFAULT);
        sk_note(SK_SENDTO, 0, EFAULT);
        return (uint32_t)-1;
    }
    int log_this = sk_log_call(SK_SENDTO);
    if (log_this)
        LOGE("sockets: sendto(fd=%d, buf=%#x, len=%u, flags=%#x, to=%s) [%s]", fd,
             buf, len, flags, ab, sk_lr(e));
    ssize_t n;
    int er = 0;
    emu_exec_suspend();
    n = sendto(fd, (const void *)(uintptr_t)buf, len, flags | MSG_NOSIGNAL,
               A4 ? (const struct sockaddr *)&ss : NULL, sl);
    if (n < 0) er = errno;
    emu_exec_resume();
    if (n >= 0) {
        __sync_fetch_and_add(&sk_bytes_out_, (uint64_t)n);
        sk_note(SK_SENDTO, 1, 0);
        if (log_this)
            LOGE("sockets: sendto(fd=%d, %u bytes) -> %d [%s]", fd, len, (int)n,
                 sk_lr(e));
        return (uint32_t)n;
    }
    guest_set_errno(er);
    sk_note(SK_SENDTO, 0, er);
    if (sk_log_err(SK_SENDTO))
        LOGE("sockets: sendto(fd=%d, len=%u, to=%s) FAILED errno=%d (%s) [%s]",
             fd, len, ab, er, strerror(er), sk_lr(e));
    return (uint32_t)-1;
}

static uint32_t h_recvfrom(emu *e) {
    int fd = I0;
    uint32_t buf = A1, len = A2;
    int flags = I3;
    uint32_t ap = A4, lp = A5;
    if (len && !guest_range_ok(buf, len)) {
        guest_set_errno(EFAULT);
        sk_note(SK_RECVFROM, 0, EFAULT);
        return (uint32_t)-1;
    }
    if (ap && !lp) {
        guest_set_errno(EFAULT);
        sk_note(SK_RECVFROM, 0, EFAULT);
        return (uint32_t)-1;
    }
    int log_this = sk_log_call(SK_RECVFROM);
    if (log_this)
        LOGE("sockets: recvfrom(fd=%d, buf=%#x, len=%u, flags=%#x) [%s]", fd, buf,
             len, flags, sk_lr(e));
    int nb = sk_is_nonblock(fd);
    int locked = 0;   // round 155: 1 = the lock was released for this call
    for (;;) {
        if (!nb) {
            // Round 155: see sk_ready().
            if (sk_ready(fd, POLLIN)) {
                locked = 0;
            } else {
                int w = sk_wait(fd, POLLIN);
                if (w <= 0) {
                    int er = w == 0 ? EINTR : errno;
                    sk_note(SK_RECVFROM, 0, er);
                    return (uint32_t)-1;
                }
                locked = 1;
            }
        }
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        ssize_t n;
        int er = 0;
        if (locked) emu_exec_suspend();
        n = recvfrom(fd, (void *)(uintptr_t)buf, len, flags,
                     ap ? (struct sockaddr *)&ss : NULL, ap ? &sl : NULL);
        if (n < 0) er = errno;
        if (locked) emu_exec_resume();
        if (n >= 0) {
            char ab[128] = "-";
            if (ap) {
                sk_addr_out(ap, lp, (const struct sockaddr *)&ss, sl);
                sk_addr_str((const struct sockaddr *)&ss, sl, ab, sizeof ab);
            }
            __sync_fetch_and_add(&sk_bytes_in_, (uint64_t)n);
            sk_note(SK_RECVFROM, 1, 0);
            sk_conn_io(fd, 0, n);
            if (log_this)
                LOGE("sockets: recvfrom(fd=%d, want=%u) -> %d from %s [%s]", fd,
                     len, (int)n, ab, sk_lr(e));
            return (uint32_t)n;
        }
        if (!nb && (er == EAGAIN || er == EWOULDBLOCK)) continue;
        guest_set_errno(er);
        sk_note(SK_RECVFROM, 0, er);
        if (sk_log_err(SK_RECVFROM))
            LOGE("sockets: recvfrom(fd=%d, len=%u) FAILED errno=%d (%s) [%s]", fd,
                 len, er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
}

// setsockopt: a guest timeval is two 32-bit words (bionic arm32), while the
// host's struct timeval is two 64-bit longs, so SO_RCVTIMEO/SO_SNDTIMEO are
// converted. Everything else goes through: ints, struct linger (two ints) and
// the multicast request structs have the same layout on both ABIs.
static uint32_t h_setsockopt(emu *e) {
    int fd = I0, level = I1, opt = I2;
    uint32_t val = A3;
    uint32_t olen = A4;
    int log_this = sk_log_call(SK_SETSOCKOPT);
    if (olen && !guest_range_ok(val, olen)) {
        guest_set_errno(EFAULT);
        sk_note(SK_SETSOCKOPT, 0, EFAULT);
        return (uint32_t)-1;
    }
    int r, er = 0, conv = 0;
    int32_t tsec = 0, tusec = 0;
    emu_exec_suspend();
    if (level == SOL_SOCKET && (opt == SO_RCVTIMEO || opt == SO_SNDTIMEO) &&
        olen >= 8) {
        memcpy(&tsec, (const void *)(uintptr_t)val, 4);
        memcpy(&tusec, (const void *)(uintptr_t)(val + 4), 4);
        struct timeval tv;
        tv.tv_sec = tsec;
        tv.tv_usec = tusec;
        r = setsockopt(fd, level, opt, &tv, sizeof tv);
        conv = 1;
    } else {
        r = setsockopt(fd, level, opt, (const void *)(uintptr_t)val, olen);
    }
    if (r < 0) er = errno;
    emu_exec_resume();
    if (r == 0) {
        sk_note(SK_SETSOCKOPT, 1, 0);
        if (log_this) {
            if (conv)
                LOGE("sockets: setsockopt(fd=%d, level=%d, opt=%d, timeval {%d s, "
                     "%d us}) -> 0 (converted 32-bit guest timeval) [%s]", fd,
                     level, opt, (int)tsec, (int)tusec, sk_lr(e));
            else
                LOGE("sockets: setsockopt(fd=%d, level=%d, opt=%d, len=%u) -> 0 "
                     "[%s]", fd, level, opt, olen, sk_lr(e));
        }
        return 0;
    }
    guest_set_errno(er);
    sk_note(SK_SETSOCKOPT, 0, er);
    if (sk_log_err(SK_SETSOCKOPT))
        LOGE("sockets: setsockopt(fd=%d, level=%d, opt=%d, len=%u) FAILED errno=%d "
             "(%s) [%s]", fd, level, opt, olen, er, strerror(er), sk_lr(e));
    return (uint32_t)-1;
}

static uint32_t h_getsockopt(emu *e) {
    int fd = I0, level = I1, opt = I2;
    uint32_t val = A3, lp = A4;
    if (!lp || !guest_range_ok(lp, 4) || (val && !guest_range_ok(val, 4))) {
        guest_set_errno(EFAULT);
        sk_note(SK_GETSOCKOPT, 0, EFAULT);
        return (uint32_t)-1;
    }
    uint32_t want = 0;
    memcpy(&want, (const void *)(uintptr_t)lp, 4);
    if (want > 65536) {
        guest_set_errno(EINVAL);
        sk_note(SK_GETSOCKOPT, 0, EINVAL);
        return (uint32_t)-1;
    }
    uint32_t cap = want ? want : 4;
    uint8_t stackbuf[256];
    uint8_t *buf = cap <= sizeof stackbuf ? stackbuf : (uint8_t *)malloc(cap);
    if (!buf) {
        guest_set_errno(ENOMEM);
        sk_note(SK_GETSOCKOPT, 0, ENOMEM);
        return (uint32_t)-1;
    }
    socklen_t hl = (socklen_t)cap;
    int r, er = 0;
    emu_exec_suspend();
    r = getsockopt(fd, level, opt, buf, &hl);
    if (r < 0) er = errno;
    emu_exec_resume();
    if (r == 0) {
        uint32_t out = (uint32_t)hl;
        int log_this = sk_log_call(SK_GETSOCKOPT);
        if (level == SOL_SOCKET && (opt == SO_RCVTIMEO || opt == SO_SNDTIMEO) &&
            hl >= (socklen_t)sizeof(struct timeval) && out >= 8) {
            struct timeval tv;
            memcpy(&tv, buf, sizeof tv);
            int32_t sec = (int32_t)tv.tv_sec, usec = (int32_t)tv.tv_usec;
            memcpy((void *)(uintptr_t)val, &sec, 4);
            memcpy((void *)(uintptr_t)(val + 4), &usec, 4);
            out = 8;
            if (log_this)
                LOGE("sockets: getsockopt(fd=%d, level=%d, opt=%d) -> timeval "
                     "{%d s, %d us} (converted) [%s]", fd, level, opt, (int)sec,
                     (int)usec, sk_lr(e));
        } else {
            uint32_t n = out < want ? out : want;
            if (n && val && guest_range_ok(val, n))
                memcpy((void *)(uintptr_t)val, buf, n);
            out = n;
            if (log_this)
                LOGE("sockets: getsockopt(fd=%d, level=%d, opt=%d) -> %u bytes [%s]",
                     fd, level, opt, (unsigned)out, sk_lr(e));
        }
        memcpy((void *)(uintptr_t)lp, &out, 4);
        sk_note(SK_GETSOCKOPT, 1, 0);
        if (buf != stackbuf) free(buf);
        return 0;
    }
    if (buf != stackbuf) free(buf);
    guest_set_errno(er);
    sk_note(SK_GETSOCKOPT, 0, er);
    if (sk_log_err(SK_GETSOCKOPT))
        LOGE("sockets: getsockopt(fd=%d, level=%d, opt=%d) FAILED errno=%d (%s) "
             "[%s]", fd, level, opt, er, strerror(er), sk_lr(e));
    return (uint32_t)-1;
}

static uint32_t h_getsockname(emu *e) {
    int fd = I0;
    uint32_t ap = A1, lp = A2;
    if (!lp || !guest_range_ok(lp, 4)) {
        guest_set_errno(EFAULT);
        sk_note(SK_GETSOCKNAME, 0, EFAULT);
        return (uint32_t)-1;
    }
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    int r, er = 0;
    emu_exec_suspend();
    r = getsockname(fd, (struct sockaddr *)&ss, &sl);
    if (r < 0) er = errno;
    emu_exec_resume();
    if (r == 0) {
        char ab[128] = "?";
        sk_addr_str((const struct sockaddr *)&ss, sl, ab, sizeof ab);
        sk_addr_out(ap, lp, (const struct sockaddr *)&ss, sl);
        sk_note(SK_GETSOCKNAME, 1, 0);
        if (sk_log_call(SK_GETSOCKNAME))
            LOGE("sockets: getsockname(fd=%d) -> %s [%s]", fd, ab, sk_lr(e));
        return 0;
    }
    guest_set_errno(er);
    sk_note(SK_GETSOCKNAME, 0, er);
    if (sk_log_err(SK_GETSOCKNAME))
        LOGE("sockets: getsockname(fd=%d) FAILED errno=%d (%s) [%s]", fd, er,
             strerror(er), sk_lr(e));
    return (uint32_t)-1;
}

static uint32_t h_getpeername(emu *e) {
    int fd = I0;
    uint32_t ap = A1, lp = A2;
    if (!lp || !guest_range_ok(lp, 4)) {
        guest_set_errno(EFAULT);
        sk_note(SK_GETPEERNAME, 0, EFAULT);
        return (uint32_t)-1;
    }
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    int r, er = 0;
    emu_exec_suspend();
    r = getpeername(fd, (struct sockaddr *)&ss, &sl);
    if (r < 0) er = errno;
    emu_exec_resume();
    if (r == 0) {
        char ab[128] = "?";
        sk_addr_str((const struct sockaddr *)&ss, sl, ab, sizeof ab);
        sk_addr_out(ap, lp, (const struct sockaddr *)&ss, sl);
        sk_note(SK_GETPEERNAME, 1, 0);
        if (sk_log_call(SK_GETPEERNAME))
            LOGE("sockets: getpeername(fd=%d) -> %s [%s]", fd, ab, sk_lr(e));
        return 0;
    }
    guest_set_errno(er);
    sk_note(SK_GETPEERNAME, 0, er);
    if (sk_log_err(SK_GETPEERNAME))
        LOGE("sockets: getpeername(fd=%d) FAILED errno=%d (%s) [%s]", fd, er,
             strerror(er), sk_lr(e));
    return (uint32_t)-1;
}

static uint32_t h_shutdown(emu *e) {
    int r = shutdown(I0, I1);
    if (r < 0) {
        int er = errno;
        guest_set_errno(er);
        sk_note(SK_SHUTDOWN, 0, er);
        if (sk_log_err(SK_SHUTDOWN))
            LOGE("sockets: shutdown(fd=%d, how=%d) FAILED errno=%d (%s) [%s]", I0,
                 I1, er, strerror(er), sk_lr(e));
        return (uint32_t)-1;
    }
    sk_note(SK_SHUTDOWN, 1, 0);
    if (sk_log_call(SK_SHUTDOWN))
        LOGE("sockets: shutdown(fd=%d, how=%d) -> 0 [%s]", I0, I1, sk_lr(e));
    // Round 155: the server shuts the write side down after sending its response,
    // which is the natural end of one request; summarise the connection here.
    if (I1 == SHUT_WR && sk_conn_live_) sk_conn_finished(I0, "shutdown");
    return 0;
}

// --- name resolution -------------------------------------------------------
//
// bionic's `struct addrinfo` is 32 bytes on arm32: flags/family/socktype/
// protocol/addrlen (five 32-bit words) then three 32-bit pointers. The host's
// is 48 bytes with 64-bit pointers, so the chains are rebuilt in the guest
// arena; ai_addr points at a guest sockaddr_in/in6 and ai_next is the guest
// chain. freeaddrinfo() walks that chain and frees the guest memory. The host
// chain is freed with the host's freeaddrinfo() right after conversion.
typedef struct {
    uint32_t ai_flags, ai_family, ai_socktype, ai_protocol;
    uint32_t ai_addrlen, ai_addr, ai_canonname, ai_next;
} gai32;
// The guest layout is bionic arm32's: five 32-bit words then three 32-bit
// pointers. A mismatch here would corrupt every getaddrinfo result.
_Static_assert(sizeof(gai32) == 32, "guest struct addrinfo must be 32 bytes");
_Static_assert(offsetof(gai32, ai_addrlen) == 16, "ai_addrlen offset");
_Static_assert(offsetof(gai32, ai_addr) == 20, "ai_addr offset");
_Static_assert(offsetof(gai32, ai_next) == 28, "ai_next offset");
_Static_assert(sizeof(struct sockaddr_in) == 16, "sockaddr_in must be 16 bytes");
_Static_assert(sizeof(struct sockaddr_in6) == 28, "sockaddr_in6 must be 28 bytes");
_Static_assert(offsetof(struct sockaddr_in, sin_port) == 2, "sin_port offset");

static void gai_free_chain(emu *e, uint32_t g) {
    uint32_t guard = 0;
    while (g) {
        gai32 n;
        if (!guest_range_ok(g, (uint32_t)sizeof n)) break;
        memcpy(&n, (const void *)(uintptr_t)g, sizeof n);
        if (n.ai_addr) emu_free(e, n.ai_addr);
        if (n.ai_canonname) emu_free(e, n.ai_canonname);
        uint32_t next = n.ai_next;
        emu_free(e, g);
        __sync_fetch_and_add(&gf_nodes_, 1);
        if (++guard > 4096) {
            LOGE("getaddrinfo: chain longer than 4096 nodes; stopping free");
            break;
        }
        g = next;
    }
}

static uint32_t h_freeaddrinfo(emu *e) {
    __sync_fetch_and_add(&gf_calls_, 1);
    if (A0) gai_free_chain(e, A0);
    return 0;
}

static uint32_t h_getaddrinfo(emu *e) {
    uint32_t nodep = A0, servp = A1, hintsp = A2, resp = A3;
    __sync_fetch_and_add(&gi_calls_, 1);
    if (!resp || !guest_range_ok(resp, 4)) {
        LOGE("getaddrinfo: res pointer %#x is not guest memory -> EAI_FAIL", resp);
        __sync_fetch_and_add(&gi_fail_, 1);
        return (uint32_t)EAI_FAIL;
    }
    *(uint32_t *)(uintptr_t)resp = 0;
    if ((nodep && !guest_str_ok(nodep)) || (servp && !guest_str_ok(servp))) {
        LOGE("getaddrinfo: node=%#x service=%#x is not a guest string -> EAI_FAIL",
             nodep, servp);
        __sync_fetch_and_add(&gi_fail_, 1);
        return (uint32_t)EAI_FAIL;
    }
    const char *node = nodep ? (const char *)(uintptr_t)nodep : NULL;
    const char *serv = servp ? (const char *)(uintptr_t)servp : NULL;
    struct addrinfo hh, *hres = NULL;
    memset(&hh, 0, sizeof hh);
    struct addrinfo *hints = NULL;
    if (hintsp) {
        gai32 g;
        if (!guest_range_ok(hintsp, (uint32_t)sizeof g)) {
            LOGE("getaddrinfo: hints %#x is not 32 guest bytes -> EAI_FAIL", hintsp);
            __sync_fetch_and_add(&gi_fail_, 1);
            return (uint32_t)EAI_FAIL;
        }
        memcpy(&g, (const void *)(uintptr_t)hintsp, sizeof g);
        hh.ai_flags = (int)g.ai_flags;
        hh.ai_family = (int)g.ai_family;
        hh.ai_socktype = (int)g.ai_socktype;
        hh.ai_protocol = (int)g.ai_protocol;
        hints = &hh;
        uint32_t known = (uint32_t)(AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST |
                                    AI_V4MAPPED | AI_ALL | AI_ADDRCONFIG |
                                    AI_NUMERICSERV);
        if (g.ai_flags & ~known) {
            __sync_fetch_and_add(&gi_unsupported_, 1);
            LOGE("getaddrinfo: unsupported flags %#x (known %#x) - passing them to "
                 "the host, which decides", g.ai_flags, known);
        }
        if (g.ai_family != AF_UNSPEC && g.ai_family != AF_INET &&
            g.ai_family != AF_INET6) {
            __sync_fetch_and_add(&gi_unsupported_, 1);
            LOGE("getaddrinfo: unsupported family %u (only AF_UNSPEC/AF_INET/"
                 "AF_INET6 are converted) - passing it to the host",
                 g.ai_family);
        }
    }
    if (misc_log_call())
        LOGE("getaddrinfo(\"%s\", \"%s\", hints=%s) [%s]", node ? node : "(null)",
             serv ? serv : "(null)",
             hints ? "yes" : "no", sk_lr(e));
    // DNS can take seconds. The lock must not be held (round 136); getaddrinfo
    // has no pollable handle, so the whole lookup runs released rather than in
    // 20 ms slices.
    emu_exec_suspend();
    int r = getaddrinfo(node, serv, hints, &hres);
    emu_exec_resume();
    if (r != 0) {
        __sync_fetch_and_add(&gi_fail_, 1);
        LOGE("getaddrinfo(\"%s\", \"%s\") -> %d (%s): no guest chain built",
             node ? node : "(null)", serv ? serv : "(null)", r, gai_strerror(r));
        return (uint32_t)r;
    }
    uint32_t head = 0, prev = 0;
    int n = 0, skipped = 0;
    for (struct addrinfo *ai = hres; ai; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6 &&
            ai->ai_family != AF_UNIX) {
            if (skipped++ < 4)
                LOGE("getaddrinfo: skipping entry with family %d (no guest sockaddr "
                     "conversion)", ai->ai_family);
            continue;
        }
        uint32_t node_g = emu_alloc(e, (uint32_t)sizeof(gai32));
        uint32_t addr_g = 0, canon_g = 0;
        if (!node_g) goto gai_nomem;
        if (ai->ai_addr && ai->ai_addrlen) {
            addr_g = emu_alloc(e, (uint32_t)ai->ai_addrlen);
            if (!addr_g) { emu_free(e, node_g); goto gai_nomem; }
            memcpy((void *)(uintptr_t)addr_g, ai->ai_addr, ai->ai_addrlen);
        }
        if (ai->ai_canonname) {
            size_t cl = strlen(ai->ai_canonname) + 1;
            canon_g = emu_alloc(e, (uint32_t)cl);
            if (!canon_g) {
                if (addr_g) emu_free(e, addr_g);
                emu_free(e, node_g);
                goto gai_nomem;
            }
            memcpy((void *)(uintptr_t)canon_g, ai->ai_canonname, cl);
        }
        gai32 gn;
        memset(&gn, 0, sizeof gn);
        gn.ai_flags = (uint32_t)ai->ai_flags;
        gn.ai_family = (uint32_t)ai->ai_family;
        gn.ai_socktype = (uint32_t)ai->ai_socktype;
        gn.ai_protocol = (uint32_t)ai->ai_protocol;
        gn.ai_addrlen = (uint32_t)ai->ai_addrlen;
        gn.ai_addr = addr_g;
        gn.ai_canonname = canon_g;
        gn.ai_next = 0;
        memcpy((void *)(uintptr_t)node_g, &gn, sizeof gn);
        if (prev) {
            uint32_t nextoff = (uint32_t)offsetof(gai32, ai_next);
            memcpy((void *)(uintptr_t)(prev + nextoff), &node_g, 4);
        } else {
            head = node_g;
        }
        prev = node_g;
        n++;
    }
    freeaddrinfo(hres);
    *(uint32_t *)(uintptr_t)resp = head;
    __sync_fetch_and_add(&gi_ok_, 1);
    __sync_fetch_and_add(&gi_entries_, (uint64_t)n);
    {
        char ab[128] = "-";
        if (head) {
            gai32 first;
            memcpy(&first, (const void *)(uintptr_t)head, sizeof first);
            if (first.ai_addr && first.ai_addrlen >= 2)
                sk_addr_str((const struct sockaddr *)(uintptr_t)first.ai_addr,
                            (socklen_t)first.ai_addrlen, ab, sizeof ab);
        }
        LOGE("getaddrinfo(\"%s\", \"%s\") -> 0: %d guest entr%s, first=%s [%s]",
             node ? node : "(null)", serv ? serv : "(null)", n,
             n == 1 ? "y" : "ies", ab, sk_lr(e));
    }
    return 0;

gai_nomem:
    freeaddrinfo(hres);
    gai_free_chain(e, head);
    *(uint32_t *)(uintptr_t)resp = 0;
    __sync_fetch_and_add(&gi_fail_, 1);
    LOGE("getaddrinfo: out of guest heap while building the chain -> EAI_MEMORY");
    return (uint32_t)EAI_MEMORY;
}

// gai_strerror: return a guest string (the guest may print it).
static uint32_t h_gai_strerror(emu *e) {
    static uint32_t cache_codes[16];
    static uint32_t cache_str[16];
    static int ncache;
    int code = I0;
    for (int i = 0; i < ncache; i++)
        if (cache_codes[i] == (uint32_t)code) return cache_str[i];
    const char *s = gai_strerror(code);
    if (!s) s = "unknown error";
    uint32_t g = emu_alloc(e, (uint32_t)strlen(s) + 1);
    if (!g) return 0;
    memcpy((void *)(uintptr_t)g, s, strlen(s) + 1);
    if (ncache < 16) {
        cache_codes[ncache] = (uint32_t)code;
        cache_str[ncache] = g;
        ncache++;
    }
    return g;
}

// gethostbyname: build a guest `struct hostent` (20 bytes: name, aliases,
// addrtype, length, addr_list - all 32-bit pointers/ints) from getaddrinfo.
// The result is cached per name because the guest API has no free and Mono calls
// it from a lookup path.
typedef struct {
    uint32_t h_name, h_aliases, h_addrtype, h_length, h_addr_list;
} hostent32;
_Static_assert(sizeof(hostent32) == 20, "guest struct hostent must be 20 bytes");

static pthread_mutex_t gh_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { char name[128]; uint32_t guest; } gh_cache[4];
static int gh_ncache;

static uint32_t h_gethostbyname(emu *e) {
    __sync_fetch_and_add(&gh_calls_, 1);
    if (!C0 || !guest_str_ok(A0)) {
        LOGE("gethostbyname(%#x): not a guest string -> h_errno=HOST_NOT_FOUND", A0);
        *(uint32_t *)(uintptr_t)(data_base() + D_HERRNO) = HOST_NOT_FOUND;
        return 0;
    }
    char name[128];
    snprintf(name, sizeof name, "%s", C0);
    pthread_mutex_lock(&gh_lock);
    for (int i = 0; i < gh_ncache; i++) {
        if (!strcmp(gh_cache[i].name, name)) {
            uint32_t g = gh_cache[i].guest;
            pthread_mutex_unlock(&gh_lock);
            __sync_fetch_and_add(&gh_ok_, 1);
            if (misc_log_call())
                LOGE("gethostbyname(\"%s\") -> cached hostent %#x [%s]", name, g,
                     sk_lr(e));
            return g;
        }
    }
    pthread_mutex_unlock(&gh_lock);
    struct addrinfo hh, *res = 0;
    memset(&hh, 0, sizeof hh);
    hh.ai_family = AF_INET;
    hh.ai_flags = AI_CANONNAME;
    emu_exec_suspend();
    int r = getaddrinfo(name, NULL, &hh, &res);
    emu_exec_resume();
    if (r != 0 || !res) {
        *(uint32_t *)(uintptr_t)(data_base() + D_HERRNO) = HOST_NOT_FOUND;
        LOGE("gethostbyname(\"%s\") -> getaddrinfo %d (%s): h_errno=HOST_NOT_FOUND",
             name, r, gai_strerror(r));
        return 0;
    }
    const struct sockaddr_in *sin = NULL;
    if (res->ai_family == AF_INET && res->ai_addr &&
        res->ai_addrlen >= (socklen_t)sizeof(struct sockaddr_in))
        sin = (const struct sockaddr_in *)res->ai_addr;
    uint32_t haddr = sin ? sin->sin_addr.s_addr : 0;
    if (!sin) {
        freeaddrinfo(res);
        *(uint32_t *)(uintptr_t)(data_base() + D_HERRNO) = NO_DATA;
        LOGE("gethostbyname(\"%s\"): no AF_INET address -> h_errno=NO_DATA", name);
        return 0;
    }
    uint32_t he = emu_alloc(e, (uint32_t)sizeof(hostent32));
    uint32_t gname = emu_alloc(e, (uint32_t)strlen(name) + 1);
    uint32_t aliases = emu_alloc(e, 4);
    uint32_t addrs = emu_alloc(e, 8);
    uint32_t addr = emu_alloc(e, 4);
    uint32_t out = 0;
    if (he && gname && aliases && addrs && addr) {
        memcpy((void *)(uintptr_t)gname, name, strlen(name) + 1);
        *(uint32_t *)(uintptr_t)aliases = 0;
        *(uint32_t *)(uintptr_t)addrs = addr;
        uint32_t zero = 0;
        memcpy((void *)(uintptr_t)(addrs + 4), &zero, 4);
        *(uint32_t *)(uintptr_t)addr = haddr;
        hostent32 h;
        h.h_name = gname;
        h.h_aliases = aliases;
        h.h_addrtype = AF_INET;
        h.h_length = 4;
        h.h_addr_list = addrs;
        memcpy((void *)(uintptr_t)he, &h, sizeof h);
        out = he;
        pthread_mutex_lock(&gh_lock);
        if (gh_ncache < 4) {
            snprintf(gh_cache[gh_ncache].name, sizeof gh_cache[0].name, "%s", name);
            gh_cache[gh_ncache].guest = he;
            gh_ncache++;
        }
        pthread_mutex_unlock(&gh_lock);
    } else {
        if (he) emu_free(e, he);
        if (gname) emu_free(e, gname);
        if (aliases) emu_free(e, aliases);
        if (addrs) emu_free(e, addrs);
        if (addr) emu_free(e, addr);
        *(uint32_t *)(uintptr_t)(data_base() + D_HERRNO) = TRY_AGAIN;
    }
    freeaddrinfo(res);
    *(uint32_t *)(uintptr_t)(data_base() + D_HERRNO) = out ? 0 : TRY_AGAIN;
    if (out) __sync_fetch_and_add(&gh_ok_, 1);
    LOGE("gethostbyname(\"%s\") -> hostent %#x addr %u.%u.%u.%u [%s]", name, out,
         (unsigned)(haddr & 0xff), (unsigned)((haddr >> 8) & 0xff),
         (unsigned)((haddr >> 16) & 0xff), (unsigned)((haddr >> 24) & 0xff),
         sk_lr(e));
    return out;
}

static uint32_t h_inet_addr(emu *e) {
    __sync_fetch_and_add(&ip_calls_, 1);
    if (!C0 || !guest_str_ok(A0)) {
        LOGE("inet_addr(%#x): not a guest string", A0);
        return (uint32_t)INADDR_NONE;
    }
    return (uint32_t)inet_addr(C0);
}

static uint32_t h_inet_aton(emu *e) {
    __sync_fetch_and_add(&ip_calls_, 1);
    if (!C0 || !guest_str_ok(A0) || (A1 && !guest_range_ok(A1, 4))) {
        LOGE("inet_aton(%#x, %#x): bad guest pointer", A0, A1);
        return 0;
    }
    struct in_addr in;
    int r = inet_aton(C0, &in);
    if (r && A1) memcpy((void *)(uintptr_t)A1, &in, 4);
    if (r) __sync_fetch_and_add(&ip_ok_, 1);
    return (uint32_t)r;
}

// One 16-byte guest buffer per CPU: inet_ntoa returns a static string, and a
// single shared buffer would race between guest threads.
static uint32_t inet_ntoa_buf[EMU_MAX_THREADS + 1];

static uint32_t h_inet_ntoa(emu *e) {
    __sync_fetch_and_add(&ip_calls_, 1);
    struct in_addr in;
    in.s_addr = A0;
    char *s = inet_ntoa(in);
    if (!s) return 0;
    uint32_t slot = GCPU ? (GCPU->id % (EMU_MAX_THREADS + 1)) : EMU_MAX_THREADS;
    if (!inet_ntoa_buf[slot]) {
        uint32_t g = emu_alloc(e, 16);
        if (!g) return 0;
        __sync_bool_compare_and_swap(&inet_ntoa_buf[slot], 0, g);
    }
    uint32_t g = inet_ntoa_buf[slot];
    if (!g) return 0;
    memcpy((void *)(uintptr_t)g, s, strlen(s) + 1);
    __sync_fetch_and_add(&ip_ok_, 1);
    return g;
}

static uint32_t h_inet_ntop(emu *e) {
    __sync_fetch_and_add(&ip_calls_, 1);
    int af = I0;
    uint32_t src = A1, dst = A2;
    uint32_t size = A3;
    uint32_t need = af == AF_INET ? 4 : (af == AF_INET6 ? 16 : 4);
    if (!src || !guest_range_ok(src, need) || !dst || !size ||
        !guest_range_ok(dst, size)) {
        guest_set_errno(EFAULT);
        LOGE("inet_ntop(af=%d, src=%#x, dst=%#x, size=%u): bad guest range", af,
             src, dst, size);
        return 0;
    }
    const char *r = inet_ntop(af, (const void *)(uintptr_t)src,
                              (char *)(uintptr_t)dst, (socklen_t)size);
    if (!r) {
        guest_errno_from_host();
        return 0;
    }
    __sync_fetch_and_add(&ip_ok_, 1);
    if (misc_log_call())
        LOGE("inet_ntop(af=%d) -> \"%s\" [%s]", af, (char *)(uintptr_t)dst,
             sk_lr(e));
    return dst;
}

static uint32_t h_inet_pton(emu *e) {
    __sync_fetch_and_add(&ip_calls_, 1);
    int af = I0;
    uint32_t src = A1, dst = A2;
    uint32_t need = af == AF_INET ? 4 : (af == AF_INET6 ? 16 : 4);
    if (!src || !guest_str_ok(src) || !dst || !guest_range_ok(dst, need)) {
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    int r = inet_pton(af, (const char *)(uintptr_t)src, (void *)(uintptr_t)dst);
    if (r < 0) guest_errno_from_host();
    else if (r > 0) __sync_fetch_and_add(&ip_ok_, 1);
    return (uint32_t)r;
}

static uint32_t h_gethostname(emu *e) {
    char buf[256];
    if (gethostname(buf, sizeof buf) != 0) {
        guest_errno_from_host();
        return (uint32_t)-1;
    }
    buf[sizeof buf - 1] = 0;
    if (!A0 || !A1 || !guest_range_ok(A0, A1)) {
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    uint32_t n = (uint32_t)strlen(buf);
    if (n >= A1) n = A1 - 1;
    memcpy((void *)(uintptr_t)A0, buf, n);
    ((char *)(uintptr_t)A0)[n] = 0;
    if (misc_log_call())
        LOGE("gethostname() -> \"%s\" [%s]", buf, sk_lr(e));
    return 0;
}

static uint32_t h_getnameinfo(emu *e) {
    __sync_fetch_and_add(&gn_calls_, 1);
    uint32_t sap = A0, salen = A1, hostp = A2, hostlen = A3, servp = A4;
    uint32_t servlen = A5, flags = A6;
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    if (sk_addr_in(sap, salen, &ss, &sl) != 0) {
        LOGE("getnameinfo: addr %#x len %u is not a guest sockaddr -> EAI_FAIL",
             sap, salen);
        return (uint32_t)EAI_FAIL;
    }
    if ((hostp && !guest_range_ok(hostp, hostlen)) ||
        (servp && !guest_range_ok(servp, servlen))) {
        LOGE("getnameinfo: host %#x/%u serv %#x/%u is not guest memory", hostp,
             hostlen, servp, servlen);
        return (uint32_t)EAI_FAIL;
    }
    // The guest buffers are in the arena, i.e. host-addressable: the host can
    // fill them in place (socklen_t is 32-bit on both sides).
    emu_exec_suspend();
    int r = getnameinfo((const struct sockaddr *)&ss, sl,
                        hostp ? (char *)(uintptr_t)hostp : NULL, (socklen_t)hostlen,
                        servp ? (char *)(uintptr_t)servp : NULL, (socklen_t)servlen,
                        (int)flags);
    emu_exec_resume();
    if (r == 0) __sync_fetch_and_add(&gn_ok_, 1);
    if (misc_log_call())
        LOGE("getnameinfo(flags=%#x) -> %d host=\"%s\" serv=\"%s\" [%s]", flags, r,
             hostp ? (char *)(uintptr_t)hostp : "", servp ? (char *)(uintptr_t)servp : "",
             sk_lr(e));
    return (uint32_t)r;
}

// __get_h_errno is bionic's accessor for the per-thread h_errno. The guest
// imports it (libmono/libunity do); before this round it was an unimplemented
// import returning 0, i.e. a NULL pointer for the guest to dereference.
static uint32_t h_h_errno_ptr(emu *e) { (void)e; return data_base() + D_HERRNO; }

// --- qsort ----------------------------------------------------------------
//
// qsort's comparator is guest ARM code, so it is called through
// emu_call_on_temp_cpu (the model is h_bsearch above). Heapsort: iterative, no
// host recursion and no guest stack use beyond the comparator call itself.
static int qs_cmp_call(emu *e, uint32_t cmp, uint32_t a, uint32_t b) {
    uint32_t args[2];
    args[0] = a;
    args[1] = b;
    __sync_fetch_and_add(&qs_cmp_, 1);
    return (int32_t)emu_call_on_temp_cpu(e, cmp, args, 2);
}
static void qs_sift(emu *e, uint8_t *base, uint32_t size, uint64_t root,
                    uint64_t end, uint32_t cmp, uint8_t *tmp) {
    while (root * 2 + 1 < end) {
        uint64_t child = root * 2 + 1;
        if (child + 1 < end &&
            qs_cmp_call(e, cmp, (uint32_t)(uintptr_t)(base + child * size),
                        (uint32_t)(uintptr_t)(base + (child + 1) * size)) < 0)
            child++;
        if (qs_cmp_call(e, cmp, (uint32_t)(uintptr_t)(base + root * size),
                        (uint32_t)(uintptr_t)(base + child * size)) < 0) {
            memcpy(tmp, base + root * size, size);
            memcpy(base + root * size, base + child * size, size);
            memcpy(base + child * size, tmp, size);
            root = child;
        } else {
            return;
        }
    }
}
static uint32_t h_qsort(emu *e) {
    uint32_t base = A0, n = A1, size = A2, cmp = A3;
    __sync_fetch_and_add(&qs_calls_, 1);
    uint64_t span = (uint64_t)n * (uint64_t)size;
    int range_ok = span <= 0xffffffffu && guest_range_ok(base, (uint32_t)span);
    if (qs_calls_ <= 3)
        LOGE("qsort #%llu: base=%#x n=%u size=%u cmp=%#x span=%llu range_ok=%d [%s]",
             (unsigned long long)qs_calls_, base, n, size, cmp,
             (unsigned long long)span, range_ok, sk_lr(e));
    if (n < 2 || !size || !cmp || !range_ok) {
        if (n >= 2 && (!size || !cmp || !range_ok)) {
            __sync_fetch_and_add(&qs_bad_, 1);
            LOGE("qsort: refusing n=%u size=%u cmp=%#x span=%llu range_ok=%d",
                 n, size, cmp, (unsigned long long)span, range_ok);
        }
        return 0;
    }
    __sync_fetch_and_add(&qs_elems_, (uint64_t)n);
    uint32_t tmpcap = size > 64 ? size : 64;
    uint8_t *tmp = (uint8_t *)malloc(tmpcap);
    if (!tmp) {
        LOGE("qsort: no host memory for a %u-byte swap buffer", size);
        return 0;
    }
    uint8_t *elems = (uint8_t *)(uintptr_t)base;
    uint64_t i;
    for (i = n / 2; i > 0;) {
        i--;
        qs_sift(e, elems, size, i, n, cmp, tmp);
    }
    for (i = n - 1; i > 0; i--) {
        memcpy(tmp, elems, size);
        memcpy(elems, elems + i * size, size);
        memcpy(elems + i * size, tmp, size);
        qs_sift(e, elems, size, 0, i, cmp, tmp);
    }
    free(tmp);
    return 0;
}

// Round 138: the net/name/qsort census for the thread dump. The socket part is
// the per-entry-point ok/errno tally the round report asks for.
void hostlibc_socket_report(void) {
    char line[1500];
    int off = snprintf(line, sizeof line, "sockets:");
    for (int i = 0; i < SK_COUNT && off < (int)sizeof line - 80; i++)
        off += snprintf(line + off, sizeof line - off, " %s=%llu/%llu",
                        sk_names[i], (unsigned long long)sk_st[i].calls,
                        (unsigned long long)sk_st[i].ok);
    LOGE("%s", line);
    off = snprintf(line, sizeof line, "socket errors:");
    int any = 0;
    for (int i = 0; i < SK_COUNT; i++) {
        for (int j = 0; j < 6; j++) {
            if (!sk_st[i].hist[j].n) continue;
            any = 1;
            off += snprintf(line + off, sizeof line - off, " %s:errno=%d x%llu",
                            sk_names[i], sk_st[i].hist[j].err,
                            (unsigned long long)sk_st[i].hist[j].n);
            if (off > (int)sizeof line - 90) break;
        }
        if (off > (int)sizeof line - 90) break;
    }
    if (!any) snprintf(line + off, sizeof line - off, " (none)");
    LOGE("%s", line);
    LOGE("sockets: bytes sent=%llu received=%llu | errno-histogram overflow=%llu",
         (unsigned long long)sk_bytes_out_, (unsigned long long)sk_bytes_in_,
         (unsigned long long)sk_hist_overflow_);
    // Round 155: connections still open at this dump. A request whose answer never
    // came is visible here, with how far it got (bytes in / out and the time since
    // accept), which is the difference between "the server is slow" and "the reply
    // never left".
    if (sk_conn_live_) {
        int64_t now = sk_now_ns();
        pthread_mutex_lock(&sk_conn_lock);
        for (int i = 0; i < SK_CONN_MAX; i++) {
            sk_conn *c = &sk_conn_[i];
            if (!c->used) continue;
            LOGE("resp: conn fd=%d (listen %d) STILL OPEN after %lld ms | in %llu "
                 "bytes in %llu recv, last byte %lld ms ago | out %llu bytes in "
                 "%llu send, last %lld ms ago",
                 c->fd, c->lfd, (long long)((now - c->t_open) / 1000000),
                 (unsigned long long)c->bytes_in, (unsigned long long)c->n_in,
                 c->t_in_last ? (long long)((now - c->t_in_last) / 1000000) : -1LL,
                 (unsigned long long)c->bytes_out, (unsigned long long)c->n_out,
                 c->t_out_last ? (long long)((now - c->t_out_last) / 1000000) : -1LL);
        }
        pthread_mutex_unlock(&sk_conn_lock);
    }
    LOGE("dns: getaddrinfo=%llu ok=%llu fail=%llu entries=%llu unsupported=%llu | "
         "freeaddrinfo=%llu nodes=%llu | gethostbyname=%llu/%llu | "
         "getnameinfo=%llu/%llu | inet_*=%llu/%llu",
         (unsigned long long)gi_calls_, (unsigned long long)gi_ok_,
         (unsigned long long)gi_fail_, (unsigned long long)gi_entries_,
         (unsigned long long)gi_unsupported_, (unsigned long long)gf_calls_,
         (unsigned long long)gf_nodes_, (unsigned long long)gh_calls_,
         (unsigned long long)gh_ok_, (unsigned long long)gn_calls_,
         (unsigned long long)gn_ok_, (unsigned long long)ip_calls_,
         (unsigned long long)ip_ok_);
    LOGE("qsort: calls=%llu elements=%llu comparator=%llu bad-range=%llu",
         (unsigned long long)qs_calls_, (unsigned long long)qs_elems_,
         (unsigned long long)qs_cmp_, (unsigned long long)qs_bad_);
}

// --- round 138: the remaining cheap imports -------------------------------
//
// pthread_attr_t is 4 bytes of flags on bionic arm32; the set/get pair round-
// trips the detach state through the guest attribute object instead of
// pretending (both were unimplemented imports, so getdetachstate answered 0 for
// an attribute whose set had been ignored).
static uint32_t h_pthread_attr_init(emu *e) {
    (void)e;
    if (A0 && guest_range_ok(A0, 4)) *(uint32_t *)(uintptr_t)A0 = 0;
    return 0;
}
static uint32_t h_pthread_attr_setdetachstate(emu *e) {
    (void)e;
    if (!A0 || !guest_range_ok(A0, 4)) return 22;   // EINVAL
    uint32_t state = A1;
    if (state != PTHREAD_CREATE_DETACHED && state != PTHREAD_CREATE_JOINABLE)
        return 22;
    *(uint32_t *)(uintptr_t)A0 = state;
    return 0;
}
static uint32_t h_pthread_attr_getdetachstate(emu *e) {
    (void)e;
    if (!A1 || !guest_range_ok(A1, 4)) return 22;
    uint32_t state = PTHREAD_CREATE_JOINABLE;
    if (A0 && guest_range_ok(A0, 4)) memcpy(&state, (const void *)(uintptr_t)A0, 4);
    *(uint32_t *)(uintptr_t)A1 = state;
    return 0;
}

// pthread_detach: the guest handle is either a created thread's CPU slot
// (pthread_create writes that) or a pthread_self() value (the CPU's host tid);
// resolve both. Detaching the host thread and clearing joinable is what lets
// emu_fini avoid detaching the same thread twice and keeps a later join from
// waiting on a thread nobody will reap.
static uint32_t h_pthread_detach(emu *e) {
    emu_cpu *c = 0;
    pthread_mutex_lock(&e->lock);
    c = emu_cpu_by_id(e, A0);
    if (!c && GCPU && A0 == GCPU->guest_tid) c = GCPU;
    if (!c) {
        for (int i = 0; i < EMU_MAX_THREADS; i++) {
            emu_cpu *x = e->cpus[i];
            if (x && x->guest_tid == A0) { c = x; break; }
        }
    }
    int was_joinable = 0;
    if (c && c->joinable) {
        c->joinable = 0;
        was_joinable = 1;
        if (c->host) pthread_detach(c->host);
    }
    pthread_mutex_unlock(&e->lock);
    if (!c) {
        LOGE("pthread_detach(%u): no guest thread with that handle -> ESRCH", A0);
        return 3;   // ESRCH
    }
    LOGE("pthread_detach(%u): thread %u tid %u -> 0%s", A0, c->id, c->guest_tid,
         was_joinable ? " (host thread detached)" : " (already detached)");
    return 0;
}

static uint32_t h_srand48(emu *e) {
    (void)e;
    // Guest long is 32 bits; the host's is 64, so sign-extend the seed.
    srand48((long)(int32_t)A0);
    return 0;
}
static uint32_t h_lrand48(emu *e) {
    (void)e;
    uint32_t v = (uint32_t)lrand48();
    return v;
}
static uint32_t h_isatty(emu *e) {
    (void)e;
    return (uint32_t)isatty(I0);
}
// uname: the guest's struct utsname is Linux's six 65-byte fields, so the host
// values are copied field by field into the guest struct (no layout assumption
// beyond the field size both ABIs share).
static uint32_t h_uname(emu *e) {
    struct utsname u;
    if (uname(&u) != 0) {
        guest_errno_from_host();
        return (uint32_t)-1;
    }
    if (!A0 || !guest_range_ok(A0, 6 * 65)) {
        guest_set_errno(EFAULT);
        return (uint32_t)-1;
    }
    char *g = (char *)(uintptr_t)A0;
    memset(g, 0, 6 * 65);
    snprintf(g + 0 * 65, 65, "%s", u.sysname);
    snprintf(g + 1 * 65, 65, "%s", u.nodename);
    snprintf(g + 2 * 65, 65, "%s", u.release);
    snprintf(g + 3 * 65, 65, "%s", u.version);
    snprintf(g + 4 * 65, 65, "%s", u.machine);
#if defined(__ANDROID__) || defined(__USE_GNU)
    snprintf(g + 5 * 65, 65, "%s", u.domainname);
#endif
    if (misc_log_call())
        LOGE("uname() -> %s %s %s %s [%s]", u.sysname, u.release, u.version,
             u.machine, sk_lr(e));
    return 0;
}

// ---------------------------------------------------------------------------
// bindings
// ---------------------------------------------------------------------------

#define B(name, fn) { name, fn }

static const struct { const char *name; host_fn fn; } kBindings[] = {
    B("malloc", h_malloc), B("calloc", h_calloc), B("realloc", h_realloc),
    B("free", h_free), B("memalign", h_memalign),
    B("posix_memalign", h_posix_memalign), B("mallinfo", h_mallinfo),

    B("memcpy", h_memcpy), B("memmove", h_memmove), B("memset", h_memset),
    B("memcmp", h_memcmp), B("memchr", h_memchr),
    B("__aeabi_memcpy", h_memcpy), B("__aeabi_memcpy4", h_memcpy),
    B("__aeabi_memcpy8", h_memcpy), B("__aeabi_memmove", h_memmove),
    B("__aeabi_memmove4", h_memmove), B("__aeabi_memmove8", h_memmove),
    B("__aeabi_memset", h_aeabi_memset), B("__aeabi_memset4", h_aeabi_memset),
    B("__aeabi_memset8", h_aeabi_memset),
    B("__aeabi_memclr", h_memclr), B("__aeabi_memclr4", h_memclr),
    B("__aeabi_memclr8", h_memclr),
    B("pthread_self", h_pthread_self),

    B("strlen", h_strlen), B("strcmp", h_strcmp), B("strncmp", h_strncmp),
    B("strchr", h_strchr), B("strstr", h_strstr), B("strspn", h_strspn),
    B("strpbrk", h_strpbrk), B("strncpy", h_strncpy), B("strcpy", h_strcpy),
    B("strdup", h_strdup), B("strsep", h_strsep),
    B("strcoll", h_strcoll), B("strxfrm", h_strxfrm),
    B("strtod", h_strtod), B("strtoul", h_strtoul),
    B("strerror", h_strerror), B("setlocale", h_setlocale),

    B("fopen", h_fopen), B("fdopen", h_fdopen), B("freopen", h_freopen),
    B("fclose", h_fclose), B("fflush", h_fflush), B("fread", h_fread),
    B("fwrite", h_fwrite), B("fputc", h_fputc), B("fputs", h_fputs),
    B("getc", h_getc), B("putc", h_putc), B("ungetc", h_ungetc),
    B("getwc", h_getwc), B("putwc", h_putwc), B("ungetwc", h_ungetwc),
    B("fseek", h_fseek), B("ftell", h_ftell), B("fileno", h_fileno),
    B("setvbuf", h_setvbuf), B("fprintf", h_fprintf),
    B("snprintf", h_snprintf), B("sprintf", h_sprintf),
    B("printf", h_printf), B("vprintf", h_vprintf), B("puts", h_puts),
    B("vfprintf", h_vfprintf), B("vsnprintf", h_vsnprintf), B("vsprintf", h_vsprintf),
    B("sscanf", h_sscanf), B("vasprintf", h_vasprintf), B("asprintf", h_asprintf),
    B("__android_log_print", h_android_log_print),
    B("__android_log_write", h_android_log_write),
    B("__android_log_vprint", h_android_log_vprint),
    B("read", h_read), B("write", h_write), B("writev", h_writev),
    B("open", h_open), B("readlink", h_readlink), B("getcwd", h_getcwd),
    B("strlcpy", h_strlcpy), B("getdtablesize", h_getdtablesize),
    B("setenv", h_setenv), B("unsetenv", h_unsetenv), B("putenv", h_putenv),
    // Round 95: the guest-comparator implementation is bound again; it was a
    // stub because the callback context once died with sp=0xfffffff8, a race
    // fixed in round 76. Counted by hostlibc_bsearch_stats.
    B("bsearch", h_bsearch), B("memmem", h_memmem), B("strtol", h_strtol),
    // Round 138: qsort had the same defect bsearch had until round 95 - an
    // unimplemented comparator would have to call guest code from a host sort.
    B("qsort", h_qsort),
    B("lseek", h_lseek), B("close", h_close), B("ioctl", h_ioctl),
    B("pread", h_pread), B("pread64", h_pread64),
    B("pwrite", h_pwrite), B("pwrite64", h_pwrite64),
    B("lseek64", h_lseek64), B("atoi", h_atoi), B("atol", h_atol),
    B("strcat", h_strcat), B("strncat", h_strncat), B("strrchr", h_strrchr),
    B("strtok", h_strtok), B("strcasecmp", h_strcasecmp),
    B("strncasecmp", h_strncasecmp), B("strtoll", h_strtoll),
    B("strtoull", h_strtoull),
    // Round 137: libmono calls these from its type-name parser; they were
    // unimplemented imports that answered 0 (`unimplemented import: isspace`
    // and `: isalnum` in the round-136 capture), which left the space after
    // the assembly comma untrimmed and made Type.GetType ask the loader for
    // " System, Version=2.0.0.0, ...". See the ctype section above.
    B("isalnum", h_isalnum), B("isalpha", h_isalpha), B("isspace", h_isspace),
    B("isdigit", h_isdigit), B("isxdigit", h_isxdigit),
    B("islower", h_islower), B("isupper", h_isupper),
    B("isprint", h_isprint), B("isgraph", h_isgraph),
    B("ispunct", h_ispunct), B("iscntrl", h_iscntrl), B("isblank", h_isblank),
    B("tolower", h_tolower), B("toupper", h_toupper),
    B("atan", h_atan), B("atanf", h_atanf), B("roundf", h_roundf),
    B("truncf", h_truncf), B("fmaxf", h_fmaxf), B("fminf", h_fminf),
    B("rint", h_rint), B("remainder", h_remainder), B("ldexp", h_ldexp),
    B("modf", h_modf), B("difftime", h_difftime),
    B("__errno", h_errno_cell_ptr), B("mmap", h_mmap), B("mmap64", h_mmap64), B("munmap", h_munmap),
    B("mprotect", h_mprotect), B("getpid", h_getpid), B("getuid", h_getuid), B("sysconf", h_sysconf),
    B("sleep", h_sleep),
    B("sched_get_priority_min", h_sched_min),
    B("sched_get_priority_max", h_sched_max),
    B("access", h_access), B("chmod", h_chmod), B("mkdir", h_mkdir),
    B("unlink", h_unlink), B("rmdir", h_rmdir), B("rename", h_rename),
    B("truncate", h_truncate), B("utime", h_utime), B("statfs", h_statfs),
    B("lstat", h_stat), B("realpath", h_realpath), B("fcntl", h_fcntl),
    B("dup2", h_dup2), B("pipe", h_pipe), B("opendir", h_opendir),
    B("readdir", h_readdir), B("closedir", h_closedir),
    B("puts", h_puts), B("putchar", h_putchar), B("clearerr", h_clearerr),
    B("fgets", h_fgets), B("perror", h_perror),
    B("sigaction", h_sigaction), B("__sigaction", h_sigaction),
    B("signal", h_signal), B("bsd_signal", h_signal),
    // Round 126: sigsuspend was unbound, so Boehm's suspend handler spun in guest
    // code at libmono+0x2c3170..0x2c3198 holding the execution lock (round 125).
    B("sigsuspend", h_sigsuspend),
    // Round 151: real per-thread signal plumbing. sigprocmask was h_ret0 and the
    // sigset helpers were no-ops, so a guest mask was stack garbage; sigaction
    // now stores the action and writes the real previous one back.
    B("sigprocmask", h_sigprocmask), B("pthread_sigmask", h_sigprocmask),
    B("sigemptyset", h_sigemptyset), B("sigfillset", h_sigfillset),
    B("sigaddset", h_sigaddset), B("sigdelset", h_sigdelset),
    B("sigismember", h_sigismember), B("sigaltstack", h_ret0),
    // Round 151: OpenSL ES is unimplemented; CRI must get a live fake object
    // model (a real "unsupported" answer still dereferences the null engine).
    B("slCreateEngine", h_slCreateEngine),
    B("sl_realize", h_sl_realize), B("sl_getinterface", h_sl_getinterface),
    B("sl_getstate", h_sl_getstate),
    B("sl_createplayer", h_sl_createplayer), B("sl_createmix", h_sl_createmix),
    B("sl_noop", h_sl_noop),
    // Round 246: the live buffer queue behind the player's interface object.
    B("sl_play0", h_sl_play0), B("sl_enqueue", h_sl_enqueue),
    B("sl_clear", h_sl_clear), B("sl_getst", h_sl_getst),
    B("sl_registercallback", h_sl_registercallback),
    B("sl_registercallback4", h_sl_registercallback4),
    // Round 119: Boehm's GC_stop_world suspends the other guest threads with
    // tkill(tid, SIGPWR), not pthread_kill. tkill was missing from this table,
    // so every stop-the-world sent no signal at all: the ack semaphore
    // (libmono .bss 0xc03bbda4) got 0 posts and the collector waited for ever.
    // tkill's first two arguments are (tid, sig), the same shape this handler
    // already takes for pthread_kill.
    B("kill", h_kill), B("pthread_kill", h_pthread_kill), B("tgkill", h_pthread_kill),
    B("tkill", h_pthread_kill),
    B("fork", h_retm1), B("waitpid", h_retm1), B("execl", h_retm1),
    B("ptrace", h_retm1), B("exit", h_exit), B("_exit", h_exit),
    B("pthread_equal", h_pthread_equal), B("pthread_exit", h_pthread_exit),
    B("pthread_cond_timedwait", h_pthread_cond_timedwait),
    B("pthread_cond_timedwait_relative_np", h_pthread_cond_timedwait_np),
    // bionic's cleanup stack. Round 148: these are no longer `h_ret0` - that is
    // exactly what left Mono's GC helper thread registered after it died (see the
    // block above h_pthread_cleanup_push).
    B("__pthread_cleanup_push", h_pthread_cleanup_push),
    B("__pthread_cleanup_pop", h_pthread_cleanup_pop),
    B("__system_property_get", h_system_property_get),
    B("__system_property_find", h_ret0), B("__system_property_read", h_ret0),
    B("__system_property_serial", h_ret0),
    B("__system_property_wait", h_ret0),
    B("pthread_getschedparam", h_ret0), B("pthread_setschedparam", h_ret0),
    B("pthread_attr_setschedparam", h_ret0),
    B("pthread_getcpuclockid", h_retm1),
    // Round 138: the socket family and name resolution. All of these were
    // h_retm1/h_ret0 stubs through round 137; see the socket section above.
    B("socket", h_socket), B("connect", h_connect), B("bind", h_bind),
    B("listen", h_listen), B("accept", h_accept), B("accept4", h_accept4),
    B("send", h_send), B("recv", h_recv), B("sendto", h_sendto),
    B("recvfrom", h_recvfrom), B("setsockopt", h_setsockopt),
    B("getsockopt", h_getsockopt), B("getsockname", h_getsockname),
    B("getpeername", h_getpeername), B("shutdown", h_shutdown),
    B("getaddrinfo", h_getaddrinfo), B("freeaddrinfo", h_freeaddrinfo),
    B("gai_strerror", h_gai_strerror), B("getnameinfo", h_getnameinfo),
    B("gethostbyname", h_gethostbyname), B("inet_addr", h_inet_addr),
    B("inet_aton", h_inet_aton), B("inet_ntoa", h_inet_ntoa),
    B("inet_ntop", h_inet_ntop), B("inet_pton", h_inet_pton),
    B("gethostname", h_gethostname), B("__get_h_errno", h_h_errno_ptr),
    B("poll", h_poll), B("fstat", h_fstat), B("syscall", h_syscall),
    B("stat", h_stat), B("prctl", h_zero), B("fscanf", h_zero),
    B("getenv", h_getenv), B("getauxval", h_getauxval),
    B("dlopen", h_dlopen), B("dlsym", h_dlsym), B("dlclose", h_dlclose),
    B("dlerror", h_dlerror),

    B("sinf", h_sinf), B("cosf", h_cosf), B("tanf", h_tanf),
    B("asinf", h_asinf), B("acosf", h_acosf), B("atan2f", h_atan2f),
    B("sqrtf", h_sqrtf), B("powf", h_powf), B("expf", h_expf),
    B("logf", h_logf), B("log10f", h_log10f), B("floorf", h_floorf),
    B("ceilf", h_ceilf), B("fmodf", h_fmodf), B("fabsf", h_fabsf),
    B("sin", h_sin), B("cos", h_cos), B("tan", h_tan),
    B("asin", h_asin), B("acos", h_acos), B("atan2", h_atan2),
    B("sqrt", h_sqrt), B("pow", h_pow), B("exp", h_exp), B("log", h_log),
    B("log10", h_log10), B("floor", h_floor), B("ceil", h_ceil),
    B("fmod", h_fmod), B("fabs", h_fabs), B("frexp", h_frexp),
    B("modff", h_modff), B("__isfinitef", h_isfinitef),

    B("srand48", h_srand48), B("lrand48", h_lrand48), B("isatty", h_isatty),
    B("uname", h_uname),
    B("time", h_time), B("clock", h_clock),
    B("clock_gettime", h_clock_gettime), B("gettimeofday", h_gettimeofday),
    B("clock_getres", h_clock_getres),
    // Round 134: the guest's struct tm. Without these an unimplemented import
    // returned 0 and the caller read [0] (cpu 33, the loader, died at 7,950
    // inflates; see the time section).
    B("localtime", h_localtime), B("mktime", h_mktime), B("strftime", h_strftime),
    B("nanosleep", h_nanosleep), B("usleep", h_usleep),
    B("sched_yield", h_sched_yield), B("setpriority", h_setpriority),
    B("getpriority", h_getpriority), B("gettid", h_gettid),

    B("pthread_create", h_pthread_create), B("pthread_join", h_pthread_join),
    B("pthread_key_create", h_pthread_key_create),
    B("pthread_key_delete", h_pthread_key_delete),
    B("pthread_getspecific", h_pthread_getspecific),
    B("pthread_setspecific", h_pthread_setspecific),
    B("pthread_getattr_np", h_pthread_getattr_np),
    B("pthread_attr_getstack", h_pthread_attr_getstack),
    B("pthread_attr_init", h_pthread_attr_init),
    B("pthread_attr_destroy", h_zero),
    B("pthread_attr_setdetachstate", h_pthread_attr_setdetachstate),
    B("pthread_attr_getdetachstate", h_pthread_attr_getdetachstate),
    B("pthread_detach", h_pthread_detach),
    B("pthread_attr_setstacksize", h_zero),
    B("pthread_mutex_init", h_pthread_mutex_init),
    B("pthread_mutex_destroy", h_pthread_mutex_destroy),
    B("pthread_mutex_lock", h_pthread_mutex_lock),
    B("pthread_mutex_unlock", h_pthread_mutex_unlock),
    B("pthread_mutex_trylock", h_pthread_mutex_trylock),
    B("pthread_mutexattr_init", h_zero),
    B("pthread_mutexattr_destroy", h_zero),
    B("pthread_mutexattr_settype", h_zero),
    B("pthread_cond_wait", h_pthread_cond_wait),
    B("pthread_cond_init", h_pthread_cond_init),
    B("pthread_cond_signal", h_pthread_cond_signal),
    B("pthread_cond_broadcast", h_pthread_cond_broadcast),
    B("pthread_cond_destroy", h_pthread_cond_destroy),
    B("pthread_setname_np", h_zero),

    B("sem_init", h_sem_init), B("sem_destroy", h_sem_destroy),
    B("sem_post", h_sem_post), B("sem_wait", h_sem_wait),
    B("sem_trywait", h_sem_trywait), B("sem_getvalue", h_sem_getvalue),

    B("__cxa_atexit", h_atexit), B("__cxa_finalize", h_atexit),
    B("__aeabi_atexit", h_atexit),
    // libgcc's C++ unwinder entry points: never reached unless the guest throws.
    B("__cxa_begin_cleanup", h_zero), B("__cxa_call_unexpected", h_zero),
    B("__cxa_type_match", h_zero),
    B("__cxa_guard_acquire", h_zero), B("__cxa_guard_release", h_zero),
    B("__gnu_Unwind_Find_exidx", h_find_exidx),
    B("__stack_chk_fail", h_stack_chk_fail),
    B("__stack_chk_guard", h_zero),
    B("__google_potentially_blocking_region_begin", h_zero),
    B("__google_potentially_blocking_region_end", h_zero),
    B("abort", h_abort), B("raise", h_raise),
    B("setjmp", h_setjmp), B("longjmp", h_longjmp),
    B("btowc", h_btowc), B("wctob", h_wctob), B("wctype", h_wctype),
    B("iswctype", h_iswctype),
    B("uncompress", h_uncompress), B("crc32", h_crc32),
    B("inflateInit2_", h_inflateInit2), B("inflate", h_inflate),
    B("inflateEnd", h_inflateEnd),
};

// port64: the CRI shim's native replacements for hot guest DSP functions
// (port64/scripts/cri_emu/shim/crihle.c). Weak, because the other armhost builds do not link it.
extern host_fn crihle_lookup(const char *name) __attribute__((weak));
host_fn host_lookup(const char *name) {
    if (crihle_lookup && name[0] == '_' && name[1] == '_') {
        host_fn h = crihle_lookup(name);
        if (h) return h;
    }
    for (size_t i = 0; i < sizeof kBindings / sizeof kBindings[0]; i++) {
        if (!strcmp(kBindings[i].name, name)) return kBindings[i].fn;
    }
    host_fn f = gl_lookup(name);
    if (f) return f;
    return ndk_lookup(name);
}

// A patched `svc 0` site: the syscall number is in r7, arguments in r0-r6, and
// we return to the caller through the normal thunk return.
static uint32_t guest_svc(emu *e) {
    uint32_t nr = 0;
    uc_reg_read(GCPU->uc, UC_ARM_REG_R7, &nr);
    LOGE("svc entered: r7=%u r0=%#x r1=%#x", nr, GCPU->arg[0], GCPU->arg[1]);
    switch (nr) {
    case 0x0f0005u: {          // __ARM_NR_set_tls
        uint32_t tls = GCPU->arg[0];
        uc_reg_write(GCPU->uc, UC_ARM_REG_C13_C0_3, &tls);
        LOGE("svc: set_tls(%#x)", tls);
        return 0;
    }
    case 0x0f0002u:            // __ARM_NR_cacheflush: the guest just wrote code
        LOGE("svc: cacheflush(%#x, %#x, %#x): flushing the translation cache",
             GCPU->arg[0], GCPU->arg[1], GCPU->arg[2]);
        emu_flush_tb_and_resume(GCPU->uc, 0, "svc/cacheflush");
        return 0;
    case 224:                  // gettid
        return (uint32_t)gettid();
    case 20:                   // getpid
        return (uint32_t)getpid();
    case 1:                    // exit
    case 248: {                // exit_group
        LOGE("guest called exit(%u) via svc - stopping", GCPU->arg[0]);
        GCPU->stop = 1;
        return 0;
    }
    default:
        LOGE("svc: unhandled syscall %u (%#x) r0=%#x r1=%#x", nr, nr,
             GCPU->arg[0], GCPU->arg[1]);
        return 0;
    }
}

// Round 139: the presented-frame counter. `eglSwapBuffers` reaches the guest
// through two different mechanisms (the egl.c shim table and the generic host
// thunk of an imported symbol); both are counted, and the dump prints them.
static uint32_t g_swap_thunk_calls;

uint32_t hostlibc_swap_thunk_calls(void) { return g_swap_thunk_calls; }

void host_call(emu *e, thunk_entry *t) {
    // Round 188: this is the common entry for every JNI/VM call, and everything
    // below dereferences GCPU (= armhost_cpu) - whose arg[0] sits at offset 0x10.
    // Measured on LDPlayer9 (API 28): 'signal 11 at 0x10' immediately after
    // vm:4 AttachCurrentThread from libmain's JNI_OnLoad, i.e. the per-thread CPU
    // pointer was NULL on a thread that had just been attached. Report and bail
    // instead of crashing; the counter makes the guard removable and non-silent.
    if (!armhost_cpu) {
        static uint64_t n_nocpu;
        n_nocpu++;
        if (n_nocpu <= 8 || (n_nocpu % 256) == 0)
            LOGE("host entry %s with no armhost_cpu (thread %ld): call refused (%llu so far)",
                 t->name, (long)pthread_self(), (unsigned long long)n_nocpu);
        return;
    }    const char *name = t->name;
    if (!strcmp(name, "eglSwapBuffers")) g_swap_thunk_calls++;
    if (!strcmp(name, "guest:svc")) {
        GCPU->ret = guest_svc(e);
        return;
    }
    // Report every distinct host entry point once. The list is the exact native
    // surface the guest uses, which is what has to be complete for a frame.
    {
        static struct { uint32_t hash; char name[56]; } seen[400];
        static int nseen;
        uint32_t hash = 2166136261u;
        for (const char *p = name; *p; p++) hash = (hash ^ (uint8_t)*p) * 16777619u;
        int known = 0;
        for (int i = 0; i < nseen; i++)
            if (seen[i].hash == hash && !strcmp(seen[i].name, name)) { known = 1; break; }
        if (!known) {
            if (nseen < 400) {
                seen[nseen].hash = hash;
                snprintf(seen[nseen].name, sizeof seen[0].name, "%.55s", name);
                nseen++;
            }
            LOGE("host entry: %s", name);
        }
    }
    if (arm_jni_dispatch(e, name)) return;
    // The guest obtained JNI_OnLoad from dlsym and is calling it. Run it on a
    // temporary CPU, because this thread's CPU is suspended inside this hook.
    if (!strcmp(name, "guest:JNI_OnLoad")) {
        uint32_t a[2] = { GCPU->arg[0], GCPU->arg[1] };
        uint32_t fn_tab = 0, slot4 = 0;
        if (a[0]) memcpy(&fn_tab, (const void *)(uintptr_t)a[0], 4);
        if (fn_tab) memcpy(&slot4, (const void *)(uintptr_t)(fn_tab + 0x10), 4);
        LOGE("guest is calling JNI_OnLoad(vm=%#x, reserved=%#x) [vm]=%#x "
             "[vm]+0x10=%#x", a[0], a[1], fn_tab, slot4);
        GCPU->ret = emu_call_on_temp_cpu(e, e->pending_onload, a, 2);
        return;
    }
    // Round 132: resolve once per thunk entry.  host_lookup is ~180 strcmp in
    // hostlibc plus 264 in the generated GLES table (and ndk_lookup after), and
    // that used to run on every GL call.  fn_state == 1 caches even a miss (0),
    // because the tables are immutable once the runtime starts.
    host_fn fn;
    if (t->fn_state) {
        fn = (host_fn)t->fn;
    } else {
        fn = host_lookup(name);
        t->fn = (uintptr_t)fn;
        t->fn_state = 1;
    }
    if (!fn) {
        if (!strstr(e->unk, name)) {
            size_t l = strlen(e->unk);
            if (l + strlen(name) + 2 < sizeof e->unk) {
                strcpy(e->unk + l, name);
                strcpy(e->unk + strlen(e->unk), " ");
            }
            LOGE("unimplemented import: %s", name);
        }
        // Round 125: a handler that calls an import we do not implement cannot
        // block in it, and a handler that cannot block holds the execution lock
        // for its whole life. Say so at the point it happens instead of leaving it
        // to be inferred from a deadlock.
        if (emu_in_delivery()) {
            static int delivery_unimpl_logged;
            if (delivery_unimpl_logged < 8) {
                delivery_unimpl_logged++;
                LOGE("delivery: handler called unimplemented import %s -> 0; it "
                     "cannot block here, so the execution lock stays held", name);
            }
        }
        GCPU->ret = 0;
        return;
    }
    GCPU->ret = fn(e);
}

void host_init(emu *e) {
    uint8_t *base = (uint8_t *)(uintptr_t)data_base();
    *(uint32_t *)(base + D_ERRNO) = 0;
    // Round 128: every CPU's errno cell starts at 0, like a fresh thread's TLS.
    memset(base + D_ERRNO_TAB, 0, D_ERRNO_SLOTS * 4);
    *(uint32_t *)(base + D_STACKGUARD) = 0x9e3779b9u;
    *(uint32_t *)(base + D_PAGE_SIZE) = 4096;      // bionic's __page_size
    *(uint32_t *)(base + D_ENVIRON) = 0;           // environ[0] = NULL
    *(uint32_t *)(base + D_HERRNO) = 0;            // round 138: h_errno

    // bionic's _ctype_ is `const char*` — a *pointer* to 1 + 256 bytes, not the
    // table itself, and guest code loads the pointer before indexing it.
    signed char *ct = (signed char *)(base + D_CTYPE_TAB);
    memset(ct, 0, 257);
    for (int c = 0; c < 256; c++) {
        unsigned char ch = (unsigned char)c;
        int f = 0;
        if (isupper(ch)) f |= CT_U;
        if (islower(ch)) f |= CT_L;
        if (isdigit(ch)) f |= CT_D;
        if (isspace(ch)) f |= CT_S;
        if (ispunct(ch)) f |= CT_P;
        if (iscntrl(ch)) f |= CT_C;
        if (isxdigit(ch)) f |= CT_X;
        if (ch == ' ' || ch == '\t') f |= CT_B;
        ct[c + 1] = (signed char)f;
    }
    *(uint32_t *)(base + D_CTYPE) = data_base() + D_CTYPE_TAB;
    short *lo = (short *)(base + D_TOLOWER);
    short *up = (short *)(base + D_TOUPPER);
    for (int c = 0; c < 256; c++) {
        lo[c + 1] = (short)tolower(c);
        up[c + 1] = (short)toupper(c);
    }
    memset(base + D_SF, 0, SF_COUNT * SF_SIZE);
    for (int i = 0; i < SF_COUNT; i++) {
        *(int16_t *)(base + D_SF + i * SF_SIZE + 0x0e) = (int16_t)i;   // _file
        *(int16_t *)(base + D_SF + i * SF_SIZE + 0x0c) = (int16_t)0x0008;
    }
    snprintf((char *)(base + D_STRBUF), 64, "error");
    snprintf((char *)(base + D_LOCALE), 16, "C");
    (void)e;
}

// Round 128: called from the thread dump. The counters prove the cell is being
// written (one write per failed syscall, and ENOENT for every failed open), and
// the per-CPU values prove the cells are *separate* - a shared cell is exactly
// what made Mono's `while (fd == -1 && errno == EINTR)` map loop spin.
void hostlibc_errno_report(emu *e) {
    char line[512];
    int off = snprintf(line, sizeof line, "errno: sets=%llu enoent=%llu eintr=%llu |",
                       (unsigned long long)errno_sets_,
                       (unsigned long long)errno_enoent_,
                       (unsigned long long)errno_eintr_);
    for (int i = -1; i < EMU_MAX_THREADS && off < (int)sizeof line - 40; i++) {
        emu_cpu *c = i < 0 ? &e->main_cpu : e->cpus[i];
        if (!c || !c->errno_addr) continue;
        uint32_t v = *(uint32_t *)(uintptr_t)c->errno_addr;
        if (c->id > 5 && v == 0) continue;   // only the first threads unless set
        off += snprintf(line + off, sizeof line - off, " %u@%#x=%u", c->id,
                        c->errno_addr, v);
    }
    __android_log_print(ANDROID_LOG_ERROR, "armhost", "%s", line);
}

// Called from the thread dump (emu.c): which assemblies were opened, and how
// many times each. The 108,542-method figure only means something next to this.
void host_asm_report(void) {
    char line[700];
    int off = 0;
    off += snprintf(line + off, sizeof line - off, "%d assemblies:", asm_n_);
    for (int i = 0; i < asm_n_ && off < (int)sizeof line - 40; i++)
        off += snprintf(line + off, sizeof line - off, " %s(%d)",
                        asm_paths_[i].path, asm_paths_[i].reads);
    __android_log_print(ANDROID_LOG_ERROR, "armhost", "asm: %s", line);
}
