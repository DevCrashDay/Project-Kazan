/* arm32emu.c - see arm32emu.h. Build with Unicorn 2.x (unicorn/unicorn.h). */
#include "arm32emu.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <unicorn/unicorn.h>

/* ------------------------------------------------------------ guest layout */
#define LIB_BASE      0x10000000u /* libraries, packed upward */
#define HEAP_BASE     0x40000000u
#define HEAP_SIZE     (128u << 20)
#define DATA_BASE     0x7D000000u /* data cells for imported objects, JNI tables */
#define DATA_SIZE     (1u << 20)
#define STACK_BASE    0x7E000000u
#define STACK_SIZE    (2u << 20)
#define STUB_BASE     0x7F000000u /* one 4-byte "bx lr" per stub */
#define STUB_COUNT    8192u
#define STUB_SIZE     (STUB_COUNT * 4u)
#define TRAP_ADDR     0x7F100000u /* return address of host->guest calls */

#define JNI_ENV_SLOTS 233 /* JNI 1.6 table: 4 reserved + 229 functions */
#define JNI_VM_SLOTS  8   /* 3 reserved + 5 functions */

/* Stub index space */
#define STUB_JNI_ENV   0
#define STUB_JNI_VM    (STUB_JNI_ENV + JNI_ENV_SLOTS)
#define STUB_THUNKS    256
#define STUB_MISSING   2048

#define MAX_LIBS 8
#define MAX_MISSING 512

/* -------------------------------------------------------------- ELF types */
typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version, entry, phoff, shoff, flags;
                 uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } Ehdr;
typedef struct { uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align; } Phdr;
typedef struct { uint32_t name, value, size; uint8_t info, other; uint16_t shndx; } Sym;
typedef struct { uint32_t offset, info; } Rel;
typedef struct { int32_t tag; uint32_t val; } Dyn;

enum { DT_NULL = 0, DT_NEEDED = 1, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7,
       DT_INIT = 12, DT_REL = 17, DT_RELSZ = 18, DT_JMPREL = 23, DT_INIT_ARRAY = 25, DT_INIT_ARRAYSZ = 27,
       DT_GNU_HASH = 0x6ffffef5, DT_ANDROID_REL = 0x6000000f };
enum { R_ARM_NONE = 0, R_ARM_ABS32 = 2, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22, R_ARM_RELATIVE = 23 };

typedef struct {
    char name[64];
    gaddr base;       /* load bias */
    uint32_t size;
    gaddr symtab, strtab;
    uint32_t nsyms;
    gaddr init, init_array;
    uint32_t init_array_n;
} Lib;

/* ---------------------------------------------------------------- thunks */
typedef uint64_t (*thunk_fn)(arm32emu *e);
typedef struct { const char *name; thunk_fn fn; } Thunk;

struct arm32emu {
    uc_engine *uc;
    uc_hook hook;
    Lib libs[MAX_LIBS];
    int nlibs;
    gaddr next_lib;
    char err[512];
    int depth;              /* nesting of arm32emu_call (guest -> host -> guest) */
    /* heap: bump + size-class free lists (sizes rounded to 16) */
    gaddr heap_top;
    gaddr free_lists[64];   /* classes 16..1024 step 16 */
    gaddr big_free;         /* singly linked list of big blocks */
    gaddr data_top;
    /* thunk call context */
    uint32_t ctx_sp;
    uint64_t thunk_calls;
    /* missing imports */
    char *missing[MAX_MISSING + 1];
    int nmissing;
    /* JNI */
    gaddr vm, env;
    arm32emu_jni_fn jni;
    void *jni_user;
    arm32emu_log_fn log;
    void *log_user;
    /* misc libc state */
    gaddr errno_cell, stack_guard_cell, sF_cell;
    uint32_t rand_state;
    gaddr tls_keys[64];
    int ntls;
};

static const Thunk *thunk_table(int *n);

static void seterr(arm32emu *e, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->err, sizeof e->err, fmt, ap);
    va_end(ap);
}

static uint32_t rd32(arm32emu *e, gaddr a) { uint32_t v = 0; uc_mem_read(e->uc, a, &v, 4); return v; }
static void wr32(arm32emu *e, gaddr a, uint32_t v) { uc_mem_write(e->uc, a, &v, 4); }
static uint32_t reg(arm32emu *e, int r) { uint32_t v = 0; uc_reg_read(e->uc, r, &v); return v; }
static void setreg(arm32emu *e, int r, uint32_t v) { uc_reg_write(e->uc, r, &v); }

uint32_t arm32emu_arg(arm32emu *e, int i) {
    static const int R[4] = { UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3 };
    if (i < 4) return reg(e, R[i]);
    return rd32(e, e->ctx_sp + 4u * (uint32_t)(i - 4));
}
#define A(i) arm32emu_arg(e, (i))
static float argf(arm32emu *e, int i) { uint32_t u = A(i); float f; memcpy(&f, &u, 4); return f; }
static double argd(arm32emu *e, int i) { uint64_t u = (uint64_t)A(i) | ((uint64_t)A(i + 1) << 32); double d; memcpy(&d, &u, 8); return d; }
static uint64_t retf(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t retd(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }

/* ------------------------------------------------------------------ heap */
gaddr arm32emu_malloc(arm32emu *e, uint32_t size) {
    uint32_t sz = (size + 15u) & ~15u;
    if (sz == 0) sz = 16;
    if (sz <= 1024) {
        int c = (int)(sz / 16) - 1;
        if (e->free_lists[c]) {
            gaddr p = e->free_lists[c];
            e->free_lists[c] = rd32(e, p);
            return p;
        }
    } else {
        gaddr prev = 0, cur = e->big_free;
        while (cur) {
            uint32_t bsz = rd32(e, cur - 16);
            gaddr next = rd32(e, cur);
            if (bsz >= sz && bsz <= sz * 2) {
                if (prev) wr32(e, prev, next); else e->big_free = next;
                return cur;
            }
            prev = cur; cur = next;
        }
    }
    /* 16-byte header holds the block size so free() knows its class */
    if (e->heap_top + 16 + sz > HEAP_BASE + HEAP_SIZE) return 0;
    gaddr p = e->heap_top + 16;
    wr32(e, p - 16, sz);
    e->heap_top = p + sz;
    return p;
}

void arm32emu_mfree(arm32emu *e, gaddr p) {
    if (!p) return;
    uint32_t sz = rd32(e, p - 16);
    if (sz <= 1024) {
        int c = (int)(sz / 16) - 1;
        wr32(e, p, e->free_lists[c]);
        e->free_lists[c] = p;
    } else {
        wr32(e, p, e->big_free);
        e->big_free = p;
    }
}

static uint32_t block_size(arm32emu *e, gaddr p) { return p ? rd32(e, p - 16) : 0; }

static gaddr data_alloc(arm32emu *e, uint32_t size) {
    gaddr p = (e->data_top + 15u) & ~15u;
    if (p + size > DATA_BASE + DATA_SIZE) return 0;
    e->data_top = p + size;
    return p;
}

int arm32emu_read(arm32emu *e, gaddr src, void *dst, size_t n) { return n ? (uc_mem_read(e->uc, src, dst, n) == UC_ERR_OK ? 0 : -1) : 0; }
int arm32emu_write(arm32emu *e, gaddr dst, const void *src, size_t n) { return n ? (uc_mem_write(e->uc, dst, src, n) == UC_ERR_OK ? 0 : -1) : 0; }

static uint32_t gstrlen(arm32emu *e, gaddr s) {
    char buf[256];
    uint32_t n = 0;
    for (;;) {
        if (uc_mem_read(e->uc, s + n, buf, sizeof buf) != UC_ERR_OK) {
            /* near the end of a mapping: fall back to bytewise */
            char c;
            while (uc_mem_read(e->uc, s + n, &c, 1) == UC_ERR_OK && c) n++;
            return n;
        }
        void *z = memchr(buf, 0, sizeof buf);
        if (z) return n + (uint32_t)((char *)z - buf);
        n += sizeof buf;
    }
}

int arm32emu_read_str(arm32emu *e, gaddr src, char *buf, size_t buflen) {
    if (!buflen) return -1;
    uint32_t n = src ? gstrlen(e, src) : 0;
    if (n >= buflen) n = (uint32_t)buflen - 1;
    if (n) arm32emu_read(e, src, buf, n);
    buf[n] = 0;
    return 0;
}

static char *gstrdup_host(arm32emu *e, gaddr s) {
    uint32_t n = s ? gstrlen(e, s) : 0;
    char *b = malloc(n + 1);
    if (n) arm32emu_read(e, s, b, n);
    b[n] = 0;
    return b;
}

static void gcopy(arm32emu *e, gaddr dst, gaddr src, uint32_t n) {
    if (!n || dst == src) return;
    uint8_t tmp[4096];
    if (n <= sizeof tmp) {
        uc_mem_read(e->uc, src, tmp, n);
        uc_mem_write(e->uc, dst, tmp, n);
        return;
    }
    uint8_t *b = malloc(n);
    uc_mem_read(e->uc, src, b, n);
    uc_mem_write(e->uc, dst, b, n);
    free(b);
}

static void gfill(arm32emu *e, gaddr dst, int c, uint32_t n) {
    uint8_t tmp[4096];
    memset(tmp, c, n < sizeof tmp ? n : sizeof tmp);
    while (n) {
        uint32_t k = n < sizeof tmp ? n : (uint32_t)sizeof tmp;
        uc_mem_write(e->uc, dst, tmp, k);
        dst += k; n -= k;
    }
}

/* --------------------------------------------------- printf-style formatter */
/* Reads arguments either from the current call (start word index) or, for the
 * v* variants, from a guest va_list pointer (on ARM a va_list is a pointer to the
 * saved argument words, 8-byte alignment for 64-bit values). */
typedef struct { arm32emu *e; int idx; gaddr va; } ArgCur;

static uint32_t cur_word(ArgCur *c) {
    if (c->va) { uint32_t v = rd32(c->e, c->va); c->va += 4; return v; }
    return arm32emu_arg(c->e, c->idx++);
}
static uint64_t cur_dword(ArgCur *c) {
    if (c->va) { c->va = (c->va + 7u) & ~7u; } else if (c->idx < 4) { c->idx = (c->idx + 1) & ~1; } else {
        /* stack words: align the absolute stack address to 8 */
        gaddr a = c->e->ctx_sp + 4u * (uint32_t)(c->idx - 4);
        if (a & 7u) c->idx++;
    }
    uint64_t lo = cur_word(c), hi = cur_word(c);
    return lo | (hi << 32);
}

static int gformat(arm32emu *e, char *out, size_t outlen, const char *fmt, ArgCur *c) {
    size_t o = 0;
#define PUT(ch) do { if (o + 1 < outlen) out[o] = (ch); o++; } while (0)
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { PUT(*p); continue; }
        char spec[32]; int sl = 0; spec[sl++] = '%';
        p++;
        while (*p && strchr("-+ #0123456789.*", *p) && sl < 20) {
            if (*p == '*') { sl += snprintf(spec + sl, sizeof spec - (size_t)sl, "%d", (int)cur_word(c)); p++; continue; }
            spec[sl++] = *p++;
        }
        int lng = 0;
        while (*p == 'l' || *p == 'h' || *p == 'z' || *p == 'j' || *p == 't' || *p == 'L') { if (*p == 'l') lng++; if (*p == 'j') lng = 2; p++; }
        char conv = *p;
        char tmp[512];
        if (!conv) break;
        switch (conv) {
        case '%': PUT('%'); continue;
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c': {
            spec[sl++] = 'l'; spec[sl++] = 'l'; spec[sl++] = conv; spec[sl] = 0;
            long long v;
            if (lng >= 2) v = (long long)cur_dword(c);
            else { uint32_t w = cur_word(c); v = (conv == 'd' || conv == 'i') ? (long long)(int32_t)w : (long long)w; }
            if (conv == 'c') { spec[sl - 3] = 'c'; spec[sl - 2] = 0; snprintf(tmp, sizeof tmp, spec, (int)v); }
            else snprintf(tmp, sizeof tmp, spec, v);
            break;
        }
        case 'p': snprintf(tmp, sizeof tmp, "0x%x", cur_word(c)); break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': {
            spec[sl++] = conv; spec[sl] = 0;
            uint64_t u = cur_dword(c); double d; memcpy(&d, &u, 8);
            snprintf(tmp, sizeof tmp, spec, d);
            break;
        }
        case 's': {
            spec[sl++] = 's'; spec[sl] = 0;
            char *s = gstrdup_host(e, cur_word(c));
            snprintf(tmp, sizeof tmp, spec, s);
            free(s);
            break;
        }
        default: tmp[0] = '%'; tmp[1] = conv; tmp[2] = 0;
        }
        for (char *t = tmp; *t; t++) PUT(*t);
    }
    if (outlen) out[o < outlen ? o : outlen - 1] = 0;
#undef PUT
    return (int)o;
}

static void emit_log(arm32emu *e, int prio, const char *tag, const char *msg) {
    if (e->log) e->log(prio, tag, msg, e->log_user);
    else fprintf(stderr, "[guest %d %s] %s\n", prio, tag, msg);
}

/* ------------------------------------------------------------ thunk bodies */
#define T(name) static uint64_t t_##name(arm32emu *e)

T(malloc) { return arm32emu_malloc(e, A(0)); }
T(free) { arm32emu_mfree(e, A(0)); return 0; }
T(calloc) { uint32_t n = A(0) * A(1); gaddr p = arm32emu_malloc(e, n); if (p) gfill(e, p, 0, n); return p; }
T(realloc) {
    gaddr old = A(0); uint32_t n = A(1);
    if (!old) return arm32emu_malloc(e, n);
    if (!n) { arm32emu_mfree(e, old); return 0; }
    uint32_t os = block_size(e, old);
    if (os >= n) return old;
    gaddr p = arm32emu_malloc(e, n);
    if (p) { gcopy(e, p, old, os); arm32emu_mfree(e, old); }
    return p;
}
T(memalign) {
    uint32_t al = A(0), n = A(1);
    if (al <= 16) return arm32emu_malloc(e, n);
    /* leak the slack; alignment > 16 is rare in game code */
    gaddr p = arm32emu_malloc(e, n + al);
    return (p + al - 1) & ~(al - 1);
}
T(posix_memalign) { uint32_t al = A(1), n = A(2); gaddr p = al <= 16 ? arm32emu_malloc(e, n) : ((arm32emu_malloc(e, n + al) + al - 1) & ~(al - 1)); wr32(e, A(0), p); return p ? 0 : 12; }
T(new_) { return arm32emu_malloc(e, A(0)); }
T(delete_) { arm32emu_mfree(e, A(0)); return 0; }

T(memcpy) { gcopy(e, A(0), A(1), A(2)); return A(0); }
T(memset) { gfill(e, A(0), (int)A(1), A(2)); return A(0); }
T(aeabi_memset) { gfill(e, A(0), (int)A(2), A(1)); return A(0); } /* (dest, n, c) */
T(aeabi_memclr) { gfill(e, A(0), 0, A(1)); return A(0); }
T(memcmp) {
    uint32_t n = A(2); if (!n) return 0;
    uint8_t *a = malloc(n), *b = malloc(n);
    arm32emu_read(e, A(0), a, n); arm32emu_read(e, A(1), b, n);
    int r = memcmp(a, b, n); free(a); free(b);
    return (uint32_t)(r < 0 ? -1 : r > 0);
}
T(memchr) {
    uint32_t n = A(2); if (!n) return 0;
    uint8_t *a = malloc(n); arm32emu_read(e, A(0), a, n);
    uint8_t *z = memchr(a, (int)(A(1) & 0xff), n);
    uint32_t r = z ? A(0) + (uint32_t)(z - a) : 0; free(a); return r;
}
T(strlen) { return gstrlen(e, A(0)); }
T(strcmp) { char *a = gstrdup_host(e, A(0)), *b = gstrdup_host(e, A(1)); int r = strcmp(a, b); free(a); free(b); return (uint32_t)(r < 0 ? -1 : r > 0); }
T(strncmp) { char *a = gstrdup_host(e, A(0)), *b = gstrdup_host(e, A(1)); int r = strncmp(a, b, A(2)); free(a); free(b); return (uint32_t)(r < 0 ? -1 : r > 0); }
T(strcpy) { gcopy(e, A(0), A(1), gstrlen(e, A(1)) + 1); return A(0); }
T(strncpy) {
    uint32_t n = A(2), l = gstrlen(e, A(1));
    if (l >= n) gcopy(e, A(0), A(1), n); else { gcopy(e, A(0), A(1), l); gfill(e, A(0) + l, 0, n - l); }
    return A(0);
}
T(strcat) { gcopy(e, A(0) + gstrlen(e, A(0)), A(1), gstrlen(e, A(1)) + 1); return A(0); }
T(strchr) { char *a = gstrdup_host(e, A(0)); char *z = strchr(a, (int)(A(1) & 0xff)); uint32_t r = z ? A(0) + (uint32_t)(z - a) : 0; free(a); return r; }
T(strrchr) { char *a = gstrdup_host(e, A(0)); char *z = strrchr(a, (int)(A(1) & 0xff)); uint32_t r = z ? A(0) + (uint32_t)(z - a) : 0; free(a); return r; }
T(strstr) { char *a = gstrdup_host(e, A(0)), *b = gstrdup_host(e, A(1)); char *z = strstr(a, b); uint32_t r = z ? A(0) + (uint32_t)(z - a) : 0; free(a); free(b); return r; }
T(strdup) { uint32_t n = gstrlen(e, A(0)) + 1; gaddr p = arm32emu_malloc(e, n); gcopy(e, p, A(0), n); return p; }
T(memcpy_chk) { gcopy(e, A(0), A(1), A(2)); return A(0); }
T(memset_chk) { gfill(e, A(0), (int)A(1), A(2)); return A(0); }
T(strlen_chk) { return gstrlen(e, A(0)); }
T(atoi) { char *a = gstrdup_host(e, A(0)); int r = atoi(a); free(a); return (uint32_t)r; }
T(atof) { char *a = gstrdup_host(e, A(0)); double r = atof(a); free(a); return retd(r); }
T(strtol) {
    char *a = gstrdup_host(e, A(0)); char *end; long r = strtol(a, &end, (int)A(2));
    if (A(1)) wr32(e, A(1), A(0) + (uint32_t)(end - a));
    free(a); return (uint32_t)(int32_t)r;
}
T(strtod) {
    char *a = gstrdup_host(e, A(0)); char *end; double r = strtod(a, &end);
    if (A(1)) wr32(e, A(1), A(0) + (uint32_t)(end - a));
    free(a); return retd(r);
}
T(strtof) {
    char *a = gstrdup_host(e, A(0)); char *end; float r = strtof(a, &end);
    if (A(1)) wr32(e, A(1), A(0) + (uint32_t)(end - a));
    free(a); return retf(r);
}

static uint64_t do_snprintf(arm32emu *e, gaddr dst, uint32_t n, gaddr fmt, ArgCur *c) {
    char *f = gstrdup_host(e, fmt);
    char buf[4096];
    int len = gformat(e, buf, sizeof buf, f, c);
    free(f);
    if (n) { uint32_t k = (uint32_t)strlen(buf); if (k >= n) k = n - 1; arm32emu_write(e, dst, buf, k); uint8_t z = 0; arm32emu_write(e, dst + k, &z, 1); }
    return (uint32_t)len;
}
T(snprintf) { ArgCur c = { e, 3, 0 }; return do_snprintf(e, A(0), A(1), A(2), &c); }
T(vsnprintf) { ArgCur c = { e, 0, A(3) }; return do_snprintf(e, A(0), A(1), A(2), &c); }
T(sprintf) { ArgCur c = { e, 2, 0 }; return do_snprintf(e, A(0), 0x7fffffff, A(1), &c); }
T(vsprintf) { ArgCur c = { e, 0, A(2) }; return do_snprintf(e, A(0), 0x7fffffff, A(1), &c); }
T(snprintf_chk) { ArgCur c = { e, 5, 0 }; return do_snprintf(e, A(0), A(1), A(4), &c); }
T(vsnprintf_chk) { ArgCur c = { e, 0, A(5) }; return do_snprintf(e, A(0), A(1), A(4), &c); }
T(sprintf_chk) { ArgCur c = { e, 4, 0 }; return do_snprintf(e, A(0), A(2), A(3), &c); }

static void log_fmt(arm32emu *e, int prio, gaddr tag, gaddr fmt, ArgCur *c) {
    char *t = gstrdup_host(e, tag), *f = gstrdup_host(e, fmt);
    char buf[4096];
    gformat(e, buf, sizeof buf, f, c);
    emit_log(e, prio, t, buf);
    free(t); free(f);
}
T(android_log_print) { ArgCur c = { e, 3, 0 }; log_fmt(e, (int)A(0), A(1), A(2), &c); return 1; }
T(android_log_vprint) { ArgCur c = { e, 0, A(3) }; log_fmt(e, (int)A(0), A(1), A(2), &c); return 1; }
T(android_log_write) { char *t = gstrdup_host(e, A(1)), *m = gstrdup_host(e, A(2)); emit_log(e, (int)A(0), t, m); free(t); free(m); return 1; }
T(printf) { ArgCur c = { e, 1, 0 }; char *f = gstrdup_host(e, A(0)); char buf[4096]; int n = gformat(e, buf, sizeof buf, f, &c); free(f); emit_log(e, 4, "printf", buf); return (uint32_t)n; }
T(puts) { char *m = gstrdup_host(e, A(0)); emit_log(e, 4, "puts", m); free(m); return 1; }
T(fprintf) { ArgCur c = { e, 2, 0 }; char *f = gstrdup_host(e, A(1)); char buf[4096]; int n = gformat(e, buf, sizeof buf, f, &c); free(f); emit_log(e, 4, "fprintf", buf); return (uint32_t)n; }
T(fputs) { char *m = gstrdup_host(e, A(0)); emit_log(e, 4, "fputs", m); free(m); return 1; }

/* float math (softfp: float in r0, double in r0:r1) */
#define MF1(n) T(n) { return retf(n(argf(e, 0))); }
#define MF2(n) T(n) { return retf(n(argf(e, 0), argf(e, 1))); }
#define MD1(n) T(n) { return retd(n(argd(e, 0))); }
#define MD2(n) T(n) { return retd(n(argd(e, 0), argd(e, 2))); }
MF1(sinf) MF1(cosf) MF1(tanf) MF1(sqrtf) MF1(atanf) MF1(asinf) MF1(acosf) MF1(expf) MF1(logf) MF1(log10f)
MF1(floorf) MF1(ceilf) MF1(roundf) MF1(fabsf) MF1(truncf) MF2(atan2f) MF2(powf) MF2(fmodf) MF2(fminf) MF2(fmaxf)
MD1(sin) MD1(cos) MD1(tan) MD1(sqrt) MD1(atan) MD1(asin) MD1(acos) MD1(exp) MD1(log) MD1(log10)
MD1(floor) MD1(ceil) MD1(round) MD1(fabs) MD1(trunc) MD2(atan2) MD2(pow) MD2(fmod)
T(lroundf) { return (uint32_t)(int32_t)lroundf(argf(e, 0)); }
T(lround) { return (uint32_t)(int32_t)lround(argd(e, 0)); }
T(ldexp) { return retd(ldexp(argd(e, 0), (int)A(2))); }
T(ldexpf) { return retf(ldexpf(argf(e, 0), (int)A(1))); }
T(sincosf) { float s, c; float x = argf(e, 0); s = sinf(x); c = cosf(x); arm32emu_write(e, A(1), &s, 4); arm32emu_write(e, A(2), &c, 4); return 0; }

/* misc runtime */
T(abort) { seterr(e, "guest called abort()"); uc_emu_stop(e->uc); return 0; }
T(stack_chk_fail) { seterr(e, "guest stack protector tripped (__stack_chk_fail)"); uc_emu_stop(e->uc); return 0; }
T(assert2) {
    char *f = gstrdup_host(e, A(0)), *fn = gstrdup_host(e, A(2)), *ex = gstrdup_host(e, A(3));
    seterr(e, "guest assert failed: %s at %s:%u (%s)", ex, f, A(1), fn);
    free(f); free(fn); free(ex); uc_emu_stop(e->uc); return 0;
}
T(cxa_pure_virtual) { seterr(e, "guest called a pure virtual function"); uc_emu_stop(e->uc); return 0; }
T(zero) { return 0; }
T(one) { return 1; }
T(errno_) { return e->errno_cell; }
T(cxa_guard_acquire) { uint8_t g = 0; arm32emu_read(e, A(0), &g, 1); return g ? 0 : 1; }
T(cxa_guard_release) { uint8_t g = 1; arm32emu_write(e, A(0), &g, 1); return 0; }
/* deterministic rand: same sequence on every device, unlike the host libc */
T(rand) { e->rand_state = e->rand_state * 1103515245u + 12345u; return (e->rand_state >> 1) & 0x7fffffff; }
T(srand) { e->rand_state = A(0); return 0; }
T(time) { uint32_t t = (uint32_t)time(NULL); if (A(0)) wr32(e, A(0), t); return t; }
T(gettimeofday) { struct timeval tv; gettimeofday(&tv, NULL); if (A(0)) { wr32(e, A(0), (uint32_t)tv.tv_sec); wr32(e, A(0) + 4, (uint32_t)tv.tv_usec); } return 0; }
T(clock_gettime) { struct timespec ts; clock_gettime((clockid_t)A(0), &ts); wr32(e, A(1), (uint32_t)ts.tv_sec); wr32(e, A(1) + 4, (uint32_t)ts.tv_nsec); return 0; }
T(pthread_self) { return 1; }
T(pthread_key_create) {
    if (e->ntls >= 64) return 11;
    wr32(e, A(0), (uint32_t)e->ntls); e->tls_keys[e->ntls++] = 0; return 0;
}
T(pthread_getspecific) { uint32_t k = A(0); return k < 64 ? e->tls_keys[k] : 0; }
T(pthread_setspecific) { uint32_t k = A(0); if (k < 64) e->tls_keys[k] = A(1); return 0; }
T(pthread_once) {
    /* only supports an already-run once_control; calling back into the guest
     * from a thunk is not supported */
    uint32_t v = rd32(e, A(0));
    if (v) return 0;
    seterr(e, "pthread_once on a fresh once_control needs a guest callback (not supported yet)");
    uc_emu_stop(e->uc); return 0;
}
T(sysconf) { return A(0) == 0x27 /* _SC_PAGESIZE */ ? 4096 : 1; }
T(getpid) { return 1000; }
T(dlopen) { return 0; }
T(dlsym) { char *n = gstrdup_host(e, A(1)); gaddr r = arm32emu_sym(e, n); free(n); return r; }
T(dlerror) { return 0; }

static const Thunk THUNKS[] = {
    { "malloc", t_malloc }, { "free", t_free }, { "calloc", t_calloc }, { "realloc", t_realloc },
    { "memalign", t_memalign }, { "posix_memalign", t_posix_memalign },
    { "_Znwj", t_new_ }, { "_Znaj", t_new_ }, { "_ZnwjRKSt9nothrow_t", t_new_ }, { "_ZnajRKSt9nothrow_t", t_new_ },
    { "_ZdlPv", t_delete_ }, { "_ZdaPv", t_delete_ }, { "_ZdlPvRKSt9nothrow_t", t_delete_ }, { "_ZdaPvRKSt9nothrow_t", t_delete_ },
    { "memcpy", t_memcpy }, { "memmove", t_memcpy }, { "memset", t_memset }, { "memcmp", t_memcmp }, { "memchr", t_memchr },
    { "__aeabi_memcpy", t_memcpy }, { "__aeabi_memcpy4", t_memcpy }, { "__aeabi_memcpy8", t_memcpy },
    { "__aeabi_memmove", t_memcpy }, { "__aeabi_memmove4", t_memcpy }, { "__aeabi_memmove8", t_memcpy },
    { "__aeabi_memset", t_aeabi_memset }, { "__aeabi_memset4", t_aeabi_memset }, { "__aeabi_memset8", t_aeabi_memset },
    { "__aeabi_memclr", t_aeabi_memclr }, { "__aeabi_memclr4", t_aeabi_memclr }, { "__aeabi_memclr8", t_aeabi_memclr },
    { "__memcpy_chk", t_memcpy_chk }, { "__memmove_chk", t_memcpy_chk }, { "__memset_chk", t_memset_chk },
    { "__strlen_chk", t_strlen_chk },
    { "strlen", t_strlen }, { "strcmp", t_strcmp }, { "strncmp", t_strncmp }, { "strcpy", t_strcpy }, { "strncpy", t_strncpy },
    { "strcat", t_strcat }, { "strchr", t_strchr }, { "strrchr", t_strrchr }, { "strstr", t_strstr }, { "strdup", t_strdup },
    { "atoi", t_atoi }, { "atof", t_atof }, { "strtol", t_strtol }, { "strtod", t_strtod }, { "strtof", t_strtof },
    { "snprintf", t_snprintf }, { "vsnprintf", t_vsnprintf }, { "sprintf", t_sprintf }, { "vsprintf", t_vsprintf },
    { "__snprintf_chk", t_snprintf_chk }, { "__vsnprintf_chk", t_vsnprintf_chk }, { "__sprintf_chk", t_sprintf_chk },
    { "__android_log_print", t_android_log_print }, { "__android_log_vprint", t_android_log_vprint },
    { "__android_log_write", t_android_log_write }, { "printf", t_printf }, { "puts", t_puts },
    { "fprintf", t_fprintf }, { "fputs", t_fputs }, { "fflush", t_zero },
    { "sinf", t_sinf }, { "cosf", t_cosf }, { "tanf", t_tanf }, { "sqrtf", t_sqrtf }, { "atanf", t_atanf },
    { "asinf", t_asinf }, { "acosf", t_acosf }, { "expf", t_expf }, { "logf", t_logf }, { "log10f", t_log10f },
    { "floorf", t_floorf }, { "ceilf", t_ceilf }, { "roundf", t_roundf }, { "fabsf", t_fabsf }, { "truncf", t_truncf },
    { "atan2f", t_atan2f }, { "powf", t_powf }, { "fmodf", t_fmodf }, { "fminf", t_fminf }, { "fmaxf", t_fmaxf },
    { "sin", t_sin }, { "cos", t_cos }, { "tan", t_tan }, { "sqrt", t_sqrt }, { "atan", t_atan }, { "asin", t_asin },
    { "acos", t_acos }, { "exp", t_exp }, { "log", t_log }, { "log10", t_log10 }, { "floor", t_floor }, { "ceil", t_ceil },
    { "round", t_round }, { "fabs", t_fabs }, { "trunc", t_trunc }, { "atan2", t_atan2 }, { "pow", t_pow }, { "fmod", t_fmod },
    { "lroundf", t_lroundf }, { "lround", t_lround }, { "ldexp", t_ldexp }, { "ldexpf", t_ldexpf }, { "sincosf", t_sincosf },
    { "abort", t_abort }, { "__stack_chk_fail", t_stack_chk_fail }, { "__assert2", t_assert2 },
    { "__cxa_pure_virtual", t_cxa_pure_virtual }, { "__cxa_atexit", t_zero }, { "__cxa_finalize", t_zero },
    { "atexit", t_zero }, { "__errno", t_errno_ },
    { "__cxa_guard_acquire", t_cxa_guard_acquire }, { "__cxa_guard_release", t_cxa_guard_release }, { "__cxa_guard_abort", t_zero },
    { "rand", t_rand }, { "srand", t_srand }, { "lrand48", t_rand }, { "srand48", t_srand }, { "random", t_rand }, { "srandom", t_srand },
    { "time", t_time }, { "gettimeofday", t_gettimeofday }, { "clock_gettime", t_clock_gettime },
    { "usleep", t_zero }, { "nanosleep", t_zero }, { "sched_yield", t_zero },
    { "pthread_mutex_init", t_zero }, { "pthread_mutex_lock", t_zero }, { "pthread_mutex_unlock", t_zero },
    { "pthread_mutex_trylock", t_zero }, { "pthread_mutex_destroy", t_zero },
    { "pthread_mutexattr_init", t_zero }, { "pthread_mutexattr_settype", t_zero }, { "pthread_mutexattr_destroy", t_zero },
    { "pthread_cond_init", t_zero }, { "pthread_cond_signal", t_zero }, { "pthread_cond_broadcast", t_zero }, { "pthread_cond_destroy", t_zero },
    { "pthread_self", t_pthread_self }, { "pthread_key_create", t_pthread_key_create },
    { "pthread_getspecific", t_pthread_getspecific }, { "pthread_setspecific", t_pthread_setspecific },
    { "pthread_once", t_pthread_once }, { "sysconf", t_sysconf }, { "getpid", t_getpid }, { "gettid", t_getpid },
    { "dlopen", t_dlopen }, { "dlsym", t_dlsym }, { "dlerror", t_dlerror }, { "dlclose", t_zero },
    { "__gnu_Unwind_Find_exidx", t_zero }, { "dl_unwind_find_exidx", t_zero }, { "isatty", t_zero },
    { "__google_potentially_blocking_region_begin", t_zero }, { "__google_potentially_blocking_region_end", t_zero },
    { "raise", t_one },
};

static const Thunk *thunk_table(int *n) { *n = (int)(sizeof THUNKS / sizeof THUNKS[0]); return THUNKS; }

/* -------------------------------------------------------- stub dispatching */
static void hook_stub(uc_engine *uc, uint64_t addr, uint32_t size, void *ud) {
    (void)uc; (void)size;
    arm32emu *e = ud;
    uint32_t idx = (uint32_t)(addr - STUB_BASE) / 4u;
    e->ctx_sp = reg(e, UC_ARM_REG_SP);
    e->thunk_calls++;
    uint64_t r = 0;
    if (idx < STUB_JNI_VM) {
        if (!e->jni) { seterr(e, "guest called JNIEnv slot %u but no JNI handler is set", idx); uc_emu_stop(e->uc); return; }
        r = e->jni(e, 0, (int)idx, e->jni_user);
    } else if (idx < STUB_JNI_VM + JNI_VM_SLOTS) {
        int slot = (int)(idx - STUB_JNI_VM);
        if (slot == 6 /* GetEnv(vm, void** env, version) */) { wr32(e, A(1), e->env); r = 0; }
        else if (slot == 4 || slot == 7 /* AttachCurrentThread(AsDaemon) */) { if (A(1)) wr32(e, A(1), e->env); r = 0; }
        else if (slot == 5 /* DetachCurrentThread */) r = 0;
        else if (e->jni) r = e->jni(e, 1, slot, e->jni_user);
    } else if (idx >= STUB_THUNKS && idx < STUB_MISSING) {
        int n; const Thunk *t = thunk_table(&n);
        int k = (int)(idx - STUB_THUNKS);
        if (k < n) r = t[k].fn(e);
    } else if (idx >= STUB_MISSING && (int)(idx - STUB_MISSING) < e->nmissing) {
        seterr(e, "guest called unimplemented import '%s'", e->missing[idx - STUB_MISSING]);
        uc_emu_stop(e->uc);
        return;
    } else {
        seterr(e, "guest jumped into an unknown stub %u", idx);
        uc_emu_stop(e->uc);
        return;
    }
    setreg(e, UC_ARM_REG_R0, (uint32_t)r);
    setreg(e, UC_ARM_REG_R1, (uint32_t)(r >> 32));
}

/* ------------------------------------------------------------------- setup */
arm32emu *arm32emu_new(char *err, size_t errlen) {
    arm32emu *e = calloc(1, sizeof *e);
    uc_err u = uc_open(UC_ARCH_ARM, UC_MODE_ARM, &e->uc);
    if (u != UC_ERR_OK) {
        if (err) snprintf(err, errlen, "uc_open: %s", uc_strerror(u));
        free(e); return NULL;
    }
    uc_ctl_set_cpu_model(e->uc, UC_CPU_ARM_CORTEX_A15);
    uc_mem_map(e->uc, HEAP_BASE, HEAP_SIZE, UC_PROT_READ | UC_PROT_WRITE);
    uc_mem_map(e->uc, DATA_BASE, DATA_SIZE, UC_PROT_READ | UC_PROT_WRITE);
    uc_mem_map(e->uc, STACK_BASE, STACK_SIZE, UC_PROT_READ | UC_PROT_WRITE);
    uc_mem_map(e->uc, STUB_BASE, STUB_SIZE, UC_PROT_READ | UC_PROT_EXEC);
    uc_mem_map(e->uc, TRAP_ADDR, 0x1000, UC_PROT_READ | UC_PROT_EXEC);
    uint32_t *stubs = malloc(STUB_SIZE);
    for (uint32_t i = 0; i < STUB_COUNT; i++) stubs[i] = 0xe12fff1eu; /* bx lr */
    uc_mem_write(e->uc, STUB_BASE, stubs, STUB_SIZE);
    free(stubs);
    uc_hook_add(e->uc, &e->hook, UC_HOOK_CODE, hook_stub, e, STUB_BASE, STUB_BASE + STUB_SIZE - 1);

    /* VFP/NEON on: CPACR full access to cp10/cp11, FPEXC.EN */
    uint32_t cpacr = 0x00f00000u, fpexc = 0x40000000u;
    uc_reg_write(e->uc, UC_ARM_REG_C1_C0_2, &cpacr);
    uc_reg_write(e->uc, UC_ARM_REG_FPEXC, &fpexc);

    e->heap_top = HEAP_BASE;
    e->data_top = DATA_BASE;
    e->next_lib = LIB_BASE;
    e->rand_state = 1;

    /* JNI tables: [vtable ptr][functions...] */
    gaddr envtab = data_alloc(e, JNI_ENV_SLOTS * 4);
    for (uint32_t i = 0; i < JNI_ENV_SLOTS; i++) wr32(e, envtab + 4 * i, STUB_BASE + 4 * (STUB_JNI_ENV + i));
    e->env = data_alloc(e, 16); wr32(e, e->env, envtab);
    gaddr vmtab = data_alloc(e, JNI_VM_SLOTS * 4);
    for (uint32_t i = 0; i < JNI_VM_SLOTS; i++) wr32(e, vmtab + 4 * i, STUB_BASE + 4 * (STUB_JNI_VM + i));
    e->vm = data_alloc(e, 16); wr32(e, e->vm, vmtab);

    e->errno_cell = data_alloc(e, 4);
    e->stack_guard_cell = data_alloc(e, 4); wr32(e, e->stack_guard_cell, 0x5ec0de42u);
    e->sF_cell = data_alloc(e, 84 * 3);
    return e;
}

void arm32emu_free(arm32emu *e) {
    if (!e) return;
    for (int i = 0; i < e->nmissing; i++) free(e->missing[i]);
    uc_close(e->uc);
    free(e);
}

void arm32emu_set_jni(arm32emu *e, arm32emu_jni_fn fn, void *user) { e->jni = fn; e->jni_user = user; }
void arm32emu_set_log(arm32emu *e, arm32emu_log_fn fn, void *user) { e->log = fn; e->log_user = user; }
const char *arm32emu_error(arm32emu *e) { return e->err; }
gaddr arm32emu_guest_vm(arm32emu *e) { return e->vm; }
gaddr arm32emu_guest_env(arm32emu *e) { return e->env; }
uint64_t arm32emu_thunk_calls(arm32emu *e) { return e->thunk_calls; }
const char *const *arm32emu_missing_imports(arm32emu *e) { e->missing[e->nmissing] = NULL; return (const char *const *)e->missing; }

static gaddr lib_lookup(arm32emu *e, Lib *L, const char *name) {
    char nm[256];
    for (uint32_t i = 1; i < L->nsyms; i++) {
        Sym s;
        arm32emu_read(e, L->symtab + i * 16, &s, sizeof s);
        if (s.shndx == 0 || (s.info >> 4) == 0 /* LOCAL */) continue;
        arm32emu_read_str(e, L->strtab + s.name, nm, sizeof nm);
        if (strcmp(nm, name) == 0) return L->base + s.value;
    }
    return 0;
}

gaddr arm32emu_sym(arm32emu *e, const char *name) {
    for (int i = e->nlibs - 1; i >= 0; i--) {
        gaddr a = lib_lookup(e, &e->libs[i], name);
        if (a) return a;
    }
    return 0;
}

static gaddr resolve_import(arm32emu *e, const char *name, int is_object, uint32_t objsize) {
    for (int i = e->nlibs - 2; i >= 0; i--) { /* earlier libs; the current one is last */
        gaddr a = lib_lookup(e, &e->libs[i], name);
        if (a) return a;
    }
    if (strcmp(name, "__stack_chk_guard") == 0) return e->stack_guard_cell;
    if (strcmp(name, "__sF") == 0) return e->sF_cell;
    if (is_object) {
        gaddr c = data_alloc(e, objsize ? objsize : 64);
        return c;
    }
    int n; const Thunk *t = thunk_table(&n);
    for (int k = 0; k < n; k++)
        if (strcmp(t[k].name, name) == 0) return STUB_BASE + 4u * (STUB_THUNKS + (uint32_t)k);
    for (int k = 0; k < e->nmissing; k++)
        if (strcmp(e->missing[k], name) == 0) return STUB_BASE + 4u * (STUB_MISSING + (uint32_t)k);
    if (e->nmissing < MAX_MISSING) {
        e->missing[e->nmissing] = strdup(name);
        return STUB_BASE + 4u * (STUB_MISSING + (uint32_t)e->nmissing++);
    }
    return 0;
}

static int apply_rels(arm32emu *e, Lib *L, gaddr rel, uint32_t size) {
    char nm[256];
    for (uint32_t off = 0; off < size; off += 8) {
        Rel r;
        arm32emu_read(e, rel + off, &r, sizeof r);
        uint32_t type = r.info & 0xff, symi = r.info >> 8;
        gaddr P = L->base + r.offset;
        gaddr S = 0;
        if (symi) {
            Sym s;
            arm32emu_read(e, L->symtab + symi * 16, &s, sizeof s);
            arm32emu_read_str(e, L->strtab + s.name, nm, sizeof nm);
            if (s.shndx != 0) S = L->base + s.value;
            else S = resolve_import(e, nm, (s.info & 0xf) == 1 /* STT_OBJECT */, s.size);
            if (!S && (s.info >> 4) != 2 /* not WEAK */) { seterr(e, "%s: cannot resolve '%s'", L->name, nm); return -1; }
        }
        switch (type) {
        case R_ARM_NONE: break;
        case R_ARM_RELATIVE: wr32(e, P, rd32(e, P) + L->base); break;
        case R_ARM_ABS32: wr32(e, P, rd32(e, P) + S); break;
        case R_ARM_GLOB_DAT: case R_ARM_JUMP_SLOT: wr32(e, P, S); break;
        default: seterr(e, "%s: unsupported relocation type %u at 0x%x", L->name, type, r.offset); return -1;
        }
    }
    return 0;
}

int arm32emu_add_lib_mem(arm32emu *e, const char *name, const void *data, size_t size) {
    const uint8_t *d = data;
    e->err[0] = 0;
    if (e->nlibs >= MAX_LIBS) { seterr(e, "too many libraries"); return -1; }
    if (size < sizeof(Ehdr) || memcmp(d, "\x7f" "ELF", 4) != 0) { seterr(e, "%s: not an ELF file", name); return -1; }
    const Ehdr *h = (const Ehdr *)d;
    if (d[4] != 1 || h->machine != 40) { seterr(e, "%s: not a 32-bit ARM library (machine %u)", name, h->machine); return -1; }

    uint32_t lo = 0xffffffffu, hi = 0;
    const Phdr *ph = (const Phdr *)(d + h->phoff);
    uint32_t dyn_off = 0, dyn_n = 0;
    for (int i = 0; i < h->phnum; i++) {
        if (ph[i].type == 1) {
            if (ph[i].vaddr < lo) lo = ph[i].vaddr;
            if (ph[i].vaddr + ph[i].memsz > hi) hi = ph[i].vaddr + ph[i].memsz;
        }
        if (ph[i].type == 2) { dyn_off = ph[i].vaddr; dyn_n = ph[i].memsz / 8; }
    }
    lo &= ~0xfffu;
    hi = (hi + 0xfffu) & ~0xfffu;
    Lib *L = &e->libs[e->nlibs];
    memset(L, 0, sizeof *L);
    snprintf(L->name, sizeof L->name, "%s", name);
    L->base = e->next_lib - lo;
    L->size = hi - lo;
    if (uc_mem_map(e->uc, e->next_lib, L->size, UC_PROT_ALL) != UC_ERR_OK) { seterr(e, "%s: map failed", name); return -1; }
    e->next_lib += L->size + 0x10000u;
    for (int i = 0; i < h->phnum; i++)
        if (ph[i].type == 1 && ph[i].filesz)
            uc_mem_write(e->uc, L->base + ph[i].vaddr, d + ph[i].offset, ph[i].filesz);
    e->nlibs++;

    gaddr rel = 0, jmprel = 0, hash = 0, gnuhash = 0;
    uint32_t relsz = 0, pltrelsz = 0;
    for (uint32_t i = 0; i < dyn_n; i++) {
        Dyn dy;
        arm32emu_read(e, L->base + dyn_off + i * 8, &dy, sizeof dy);
        if (dy.tag == DT_NULL) break;
        switch (dy.tag) {
        case DT_SYMTAB: L->symtab = L->base + dy.val; break;
        case DT_STRTAB: L->strtab = L->base + dy.val; break;
        case DT_HASH: hash = L->base + dy.val; break;
        case DT_GNU_HASH: gnuhash = L->base + dy.val; break;
        case DT_REL: rel = L->base + dy.val; break;
        case DT_RELSZ: relsz = dy.val; break;
        case DT_JMPREL: jmprel = L->base + dy.val; break;
        case DT_PLTRELSZ: pltrelsz = dy.val; break;
        case DT_INIT: L->init = L->base + dy.val; break;
        case DT_INIT_ARRAY: L->init_array = L->base + dy.val; break;
        case DT_INIT_ARRAYSZ: L->init_array_n = dy.val / 4; break;
        case DT_RELA: seterr(e, "%s: RELA relocations not supported", name); e->nlibs--; return -1;
        case DT_ANDROID_REL: seterr(e, "%s: Android packed relocations not supported yet", name); e->nlibs--; return -1;
        }
    }
    if (hash) L->nsyms = rd32(e, hash + 4);
    else if (gnuhash) {
        /* count = highest symbol index in any bucket chain + 1 */
        uint32_t nbuckets = rd32(e, gnuhash), symoff = rd32(e, gnuhash + 4), bloom = rd32(e, gnuhash + 8);
        gaddr buckets = gnuhash + 16 + bloom * 4, chain = buckets + nbuckets * 4;
        uint32_t maxi = 0;
        for (uint32_t b = 0; b < nbuckets; b++) { uint32_t v = rd32(e, buckets + 4 * b); if (v > maxi) maxi = v; }
        if (maxi >= symoff) while (!(rd32(e, chain + 4 * (maxi - symoff)) & 1)) maxi++;
        L->nsyms = maxi + 1;
    }
    if (rel && apply_rels(e, L, rel, relsz)) { e->nlibs--; return -1; }
    if (jmprel && apply_rels(e, L, jmprel, pltrelsz)) { e->nlibs--; return -1; }
    return 0;
}

int arm32emu_add_lib_file(arm32emu *e, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { seterr(e, "cannot open %s", path); return -1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *b = malloc((size_t)n);
    size_t got = fread(b, 1, (size_t)n, f);
    fclose(f);
    const char *base = strrchr(path, '/');
    int r = got == (size_t)n ? arm32emu_add_lib_mem(e, base ? base + 1 : path, b, (size_t)n) : -1;
    free(b);
    return r;
}

uint64_t arm32emu_call(arm32emu *e, gaddr fn, const uint32_t *args, int nargs) {
    static const int R[4] = { UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3 };
    uc_context *saved = NULL;
    uint32_t sp;
    if (e->depth > 0) {
        /* re-entry from a thunk / JNI callback: keep the outer frame intact */
        if (uc_context_alloc(e->uc, &saved) != UC_ERR_OK || uc_context_save(e->uc, saved) != UC_ERR_OK) {
            seterr(e, "cannot save CPU context for a nested call"); return 0;
        }
        sp = (reg(e, UC_ARM_REG_SP) - 512u) & ~7u;
    } else {
        e->err[0] = 0;
        sp = STACK_BASE + STACK_SIZE - 64;
    }
    int nstack = nargs > 4 ? nargs - 4 : 0;
    sp -= (uint32_t)nstack * 4u;
    sp &= ~7u;
    for (int i = 0; i < nargs; i++) {
        if (i < 4) setreg(e, R[i], args[i]);
        else wr32(e, sp + 4u * (uint32_t)(i - 4), args[i]);
    }
    setreg(e, UC_ARM_REG_SP, sp);
    setreg(e, UC_ARM_REG_LR, TRAP_ADDR);
    /* start in ARM state; bit 0 of fn selects Thumb */
    uint32_t cpsr = reg(e, UC_ARM_REG_CPSR) & ~0x20u;
    setreg(e, UC_ARM_REG_CPSR, cpsr);
    e->depth++;
    uc_err u = uc_emu_start(e->uc, fn, TRAP_ADDR, 0, 0);
    e->depth--;
    if (u != UC_ERR_OK && !e->err[0])
        seterr(e, "emulation fault: %s (pc=0x%x lr=0x%x)", uc_strerror(u), reg(e, UC_ARM_REG_PC), reg(e, UC_ARM_REG_LR));
    uint64_t r = 0;
    if (!e->err[0] && reg(e, UC_ARM_REG_PC) != TRAP_ADDR) seterr(e, "guest stopped early at pc=0x%x", reg(e, UC_ARM_REG_PC));
    if (!e->err[0]) r = (uint64_t)reg(e, UC_ARM_REG_R0) | ((uint64_t)reg(e, UC_ARM_REG_R1) << 32);
    if (saved) {
        uc_context_restore(e->uc, saved);
        uc_context_free(saved);
        if (e->err[0]) uc_emu_stop(e->uc); /* propagate the failure to the outer call */
    }
    return r;
}

int arm32emu_init(arm32emu *e) {
    for (int i = 0; i < e->nlibs; i++) {
        Lib *L = &e->libs[i];
        if (L->init) { arm32emu_call(e, L->init, NULL, 0); if (e->err[0]) return -1; }
        for (uint32_t k = 0; k < L->init_array_n; k++) {
            gaddr f = rd32(e, L->init_array + 4 * k);
            if (f == 0 || f == 0xffffffffu) continue;
            arm32emu_call(e, f, NULL, 0);
            if (e->err[0]) return -1;
        }
    }
    return 0;
}
