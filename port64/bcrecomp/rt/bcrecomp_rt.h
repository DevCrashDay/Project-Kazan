#ifndef BCRECOMP_RT_H
#define BCRECOMP_RT_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Guest 32-bit virtual address space layout */
#define BCR_STREAM_BASE       0x0F000000u
#define BCR_STREAM_SIZE       0x00010000u
#define BCR_THUNK_BASE        0x10000000u
#define BCR_THUNK_SIZE        0x00010000u
#define BCR_DATA_BASE         0x10800000u
#define BCR_DATA_SIZE         0x00100000u
#define BCR_STACK_BASE        0x20000000u
#define BCR_STACK_SIZE        0x00800000u
#define BCR_THREAD_STACK_BASE 0x28000000u
#define BCR_THREAD_STACK_SIZE 0x00200000u
#define BCR_MAX_THREADS       16
#define BCR_SENTINEL          0x30000000u
#define BCR_LOAD_BASE         0x40000000u
#define BCR_CODE_LIMIT        0x00150000u
#define BCR_HEAP_BASE         0x60000000u
#define BCR_HEAP_SIZE         0x10000000u  /* 256 MiB guest heap */

typedef struct BCRCpu {
    uint32_t r[16];          /* r0..r15 (r13=sp, r14=lr, r15=scratch) */
    uint8_t  n, z, c, v;     /* APSR NZCV flags (0 or 1) */
    uint32_t fpscr;          /* FPSCR (bits 31..28 = N,Z,C,V) */
    union {
        uint32_t s[64];      /* s0..s31 at [0..31], d16..d31 at [32..63] */
        float    sf[64];
        uint64_t d[32];      /* d0..d31 */
        double   df[32];
    } vfp;
    uint32_t excl_addr;      /* LDREX guest address (0 = none) */
    uint32_t excl_val;       /* LDREX observed value */
    uint32_t errno_guest;    /* Guest address of thread-local errno int32 */
    uint32_t tid;            /* Guest thread ID */
} BCRCpu;

typedef uint32_t (*BCRChunkFn)(BCRCpu * __restrict cpu, uint8_t * __restrict arena, uint32_t pc);

extern uint8_t *bcr_arena;
extern const BCRChunkFn bcr_dispatch[BCR_CODE_LIMIT >> 1];
extern const uint8_t bcr_rsqrte_lut[512];

/* Runtime lifecycle & execution */
int      bcr_init(const char *so_path_override);
int      bcr_init_from_bytes(const uint8_t *elf_bytes, size_t elf_len);
void     bcr_run_constructors(void);
uint32_t bcr_run(BCRCpu *cpu, uint32_t start_pc, uint32_t return_sentinel);
uint32_t bcr_call_export_u32(const char *name, const uint32_t *args, int nargs);
uint64_t bcr_call_export_u64(const char *name, const uint32_t *args, int nargs);
uint32_t bcr_call_rva_u32(uint32_t target_pc, const uint32_t *args, int nargs);
uint64_t bcr_call_rva_u64(uint32_t target_pc, const uint32_t *args, int nargs);
uint32_t bcr_export_addr(const char *name);
uint32_t bcr_guest_malloc(uint32_t size);
void bcr_gl_refresh_strings(void);
void     bcr_guest_free(uint32_t ptr);
typedef uint32_t (*BCRHostCallbackAdapter)(BCRCpu *cpu, void *host_fn);
uint32_t bcr_register_callback(int slot, void *host_fn, BCRHostCallbackAdapter adapter);
uint32_t bcr_trap(BCRCpu *cpu, uint32_t rva, const char *desc);
BCRCpu  *bcr_thread_cpu(void);

/* Unaligned-safe little-endian guest memory helpers */
static inline uint8_t bcr_ld8(const uint8_t *arena, uint32_t addr) {
    return arena[addr];
}
static inline uint32_t bcr_lds8(const uint8_t *arena, uint32_t addr) {
    return (uint32_t)(int32_t)(int8_t)arena[addr];
}
static inline uint16_t bcr_ld16(const uint8_t *arena, uint32_t addr) {
    uint16_t v;
    memcpy(&v, arena + addr, 2);
    return v;
}
static inline uint32_t bcr_lds16(const uint8_t *arena, uint32_t addr) {
    int16_t v;
    memcpy(&v, arena + addr, 2);
    return (uint32_t)(int32_t)v;
}
static inline uint32_t bcr_ld32(const uint8_t *arena, uint32_t addr) {
    uint32_t v;
    memcpy(&v, arena + addr, 4);
    return v;
}
static inline uint64_t bcr_ld64(const uint8_t *arena, uint32_t addr) {
    uint64_t v;
    memcpy(&v, arena + addr, 8);
    return v;
}
static inline void bcr_st8(uint8_t *arena, uint32_t addr, uint8_t v) {
    arena[addr] = v;
}
static inline void bcr_st16(uint8_t *arena, uint32_t addr, uint16_t v) {
    memcpy(arena + addr, &v, 2);
}
static inline void bcr_st32(uint8_t *arena, uint32_t addr, uint32_t v) {
    memcpy(arena + addr, &v, 4);
}
static inline void bcr_st64(uint8_t *arena, uint32_t addr, uint64_t v) {
    memcpy(arena + addr, &v, 8);
}

/* Atomic LDREX / STREX on shared 4 GiB arena */
static inline uint32_t bcr_ldrex32(BCRCpu *cpu, uint8_t *arena, uint32_t addr) {
    uint32_t v = __atomic_load_n((uint32_t *)(arena + addr), __ATOMIC_SEQ_CST);
    cpu->excl_addr = addr;
    cpu->excl_val = v;
    return v;
}
static inline uint32_t bcr_strex32(BCRCpu *cpu, uint8_t *arena, uint32_t addr, uint32_t new_val) {
    if (cpu->excl_addr != addr) {
        cpu->excl_addr = 0;
        return 1u;
    }
    uint32_t expected = cpu->excl_val;
    cpu->excl_addr = 0;
    int ok = __atomic_compare_exchange_n(
        (uint32_t *)(arena + addr), &expected, new_val,
        0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return ok ? 0u : 1u;
}

/* Flag helpers */
static inline void bcr_nz_flags(BCRCpu *cpu, uint32_t r) {
    cpu->n = (uint8_t)(r >> 31);
    cpu->z = (uint8_t)(r == 0);
}
static inline void bcr_nzc_flags(BCRCpu *cpu, uint32_t r, uint8_t c) {
    cpu->n = (uint8_t)(r >> 31);
    cpu->z = (uint8_t)(r == 0);
    cpu->c = c;
}
static inline uint32_t bcr_add_flags(BCRCpu *cpu, uint32_t a, uint32_t b) {
    uint64_t u = (uint64_t)a + (uint64_t)b;
    uint32_t r = (uint32_t)u;
    cpu->n = (uint8_t)(r >> 31);
    cpu->z = (uint8_t)(r == 0);
    cpu->c = (uint8_t)((u >> 32) & 1u);
    cpu->v = (uint8_t)((~(a ^ b) & (a ^ r)) >> 31);
    return r;
}
static inline uint32_t bcr_adc_flags(BCRCpu *cpu, uint32_t a, uint32_t b, uint32_t cin) {
    uint64_t u = (uint64_t)a + (uint64_t)b + (uint64_t)(cin & 1u);
    uint32_t r = (uint32_t)u;
    cpu->n = (uint8_t)(r >> 31);
    cpu->z = (uint8_t)(r == 0);
    cpu->c = (uint8_t)((u >> 32) & 1u);
    cpu->v = (uint8_t)((~(a ^ b) & (a ^ r)) >> 31);
    return r;
}
static inline uint32_t bcr_sub_flags(BCRCpu *cpu, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    cpu->n = (uint8_t)(r >> 31);
    cpu->z = (uint8_t)(r == 0);
    cpu->c = (uint8_t)(a >= b);
    cpu->v = (uint8_t)(((a ^ b) & (a ^ r)) >> 31);
    return r;
}
static inline uint32_t bcr_sbc_flags(BCRCpu *cpu, uint32_t a, uint32_t b, uint32_t cin) {
    uint64_t nb = (uint64_t)(~b);
    uint64_t u = (uint64_t)a + nb + (uint64_t)(cin & 1u);
    uint32_t r = (uint32_t)u;
    cpu->n = (uint8_t)(r >> 31);
    cpu->z = (uint8_t)(r == 0);
    cpu->c = (uint8_t)((u >> 32) & 1u);
    cpu->v = (uint8_t)(((a ^ b) & (a ^ r)) >> 31);
    return r;
}

/* Barrel shifter helpers (op: 1=ASR, 2=LSL, 3=LSR, 4=ROR, 5=RRX matching Capstone) */
static inline uint32_t bcr_lsl_reg(uint32_t v, uint32_t sh, uint8_t *cout) {
    sh &= 0xFFu;
    if (sh == 0) return v;
    if (sh < 32) { *cout = (uint8_t)((v >> (32 - sh)) & 1u); return v << sh; }
    if (sh == 32) { *cout = (uint8_t)(v & 1u); return 0u; }
    *cout = 0; return 0u;
}
static inline uint32_t bcr_lsr_reg(uint32_t v, uint32_t sh, uint8_t *cout) {
    sh &= 0xFFu;
    if (sh == 0) return v;
    if (sh < 32) { *cout = (uint8_t)((v >> (sh - 1)) & 1u); return v >> sh; }
    if (sh == 32) { *cout = (uint8_t)((v >> 31) & 1u); return 0u; }
    *cout = 0; return 0u;
}
static inline uint32_t bcr_asr_reg(uint32_t v, uint32_t sh, uint8_t *cout) {
    sh &= 0xFFu;
    if (sh == 0) return v;
    if (sh < 32) {
        *cout = (uint8_t)((v >> (sh - 1)) & 1u);
        return (uint32_t)((int32_t)v >> sh);
    }
    *cout = (uint8_t)((v >> 31) & 1u);
    return (v & 0x80000000u) ? 0xFFFFFFFFu : 0u;
}
static inline uint32_t bcr_ror_reg(uint32_t v, uint32_t sh, uint8_t *cout) {
    sh &= 0xFFu;
    if (sh == 0) return v;
    uint32_t r = sh & 31u;
    if (r == 0) { *cout = (uint8_t)((v >> 31) & 1u); return v; }
    uint32_t res = (v >> r) | (v << (32 - r));
    *cout = (uint8_t)((res >> 31) & 1u);
    return res;
}

/* VFP / NEON helpers */
static inline void bcr_vcmp_f32(BCRCpu *cpu, float a, float b) {
    uint32_t nzcv;
    if (isnan(a) || isnan(b)) nzcv = 0x30000000u;        /* N=0,Z=0,C=1,V=1 */
    else if (a == b)          nzcv = 0x60000000u;        /* N=0,Z=1,C=1,V=0 */
    else if (a < b)           nzcv = 0x80000000u;        /* N=1,Z=0,C=0,V=0 */
    else                      nzcv = 0x20000000u;        /* N=0,Z=0,C=1,V=0 */
    cpu->fpscr = (cpu->fpscr & 0x0FFFFFFFu) | nzcv;
}
static inline void bcr_vcmp_f64(BCRCpu *cpu, double a, double b) {
    uint32_t nzcv;
    if (isnan(a) || isnan(b)) nzcv = 0x30000000u;
    else if (a == b)          nzcv = 0x60000000u;
    else if (a < b)           nzcv = 0x80000000u;
    else                      nzcv = 0x20000000u;
    cpu->fpscr = (cpu->fpscr & 0x0FFFFFFFu) | nzcv;
}
static inline void bcr_vmrs_nzcv(BCRCpu *cpu) {
    uint32_t top = cpu->fpscr >> 28;
    cpu->n = (uint8_t)((top >> 3) & 1u);
    cpu->z = (uint8_t)((top >> 2) & 1u);
    cpu->c = (uint8_t)((top >> 1) & 1u);
    cpu->v = (uint8_t)(top & 1u);
}

static inline int32_t bcr_vcvt_s32_f32(float x) {
    if (isnan(x)) return 0;
    if (x >= 2147483648.0f) return 2147483647;
    if (x < -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)x;
}
static inline uint32_t bcr_vcvt_u32_f32(float x) {
    if (isnan(x) || x <= 0.0f) return 0u;
    if (x >= 4294967296.0f) return 0xFFFFFFFFu;
    return (uint32_t)x;
}
static inline int32_t bcr_vcvt_s32_f64(double x) {
    if (isnan(x)) return 0;
    if (x >= 2147483647.0) return 2147483647;
    if (x <= -2147483648.0) return (int32_t)0x80000000u;
    return (int32_t)x;
}
static inline uint32_t bcr_vcvt_u32_f64(double x) {
    if (isnan(x) || x <= 0.0) return 0u;
    if (x >= 4294967295.0) return 0xFFFFFFFFu;
    return (uint32_t)x;
}

static inline uint32_t bcr_vrsqrte_u32(uint32_t u) {
    uint32_t sign = (u >> 31) & 1u;
    uint32_t exp  = (u >> 23) & 0xFFu;
    uint32_t frac = u & 0x7FFFFFu;
    if (exp == 0xFFu && frac != 0) return 0x7FC00000u;
    if (exp == 0u)                 return (sign << 31) | 0x7F800000u;
    if (sign == 1u)                return 0x7FC00000u;
    if (exp == 0xFFu)              return 0x00000000u;
    uint32_t est = bcr_rsqrte_lut[((exp & 1u) << 8) | (frac >> 15)];
    return (((380u - exp) >> 1) << 23) | (est << 15);
}
static inline float bcr_vrsqrts_f32(float a, float b) {
    /* NEON Standard FPSCR flushes denormal inputs/outputs and uses (3.0f - a*b) * 0.5f */
    return (3.0f - a * b) * 0.5f;
}

static inline uint32_t bcr_clz32(uint32_t x) {
    return x == 0 ? 32u : (uint32_t)__builtin_clz(x);
}
static inline uint32_t bcr_rev32(uint32_t x) {
    return __builtin_bswap32(x);
}

#ifdef __cplusplus
}
#endif

#endif /* BCRECOMP_RT_H */
