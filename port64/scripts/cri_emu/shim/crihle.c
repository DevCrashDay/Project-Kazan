// Port64 CRI HLE: run the hot DSP functions of the emulated 32-bit CRI library natively.
//
// Measured on the arm64 build (BlueStacks, Dojo battle, 2026-11-10): the CRI audio thread
// used 4.1-4.5 s of CPU per 5 s and still produced only 40-80% of realtime audio. A PC sampler
// put ~55% of that time in the HCA decoder (libcri+0x12c2c4 and its IMDCT callees 0x12d5bc,
// 0x12d7b0) and ~20% in the software mixer kernels (0xec198, 0xec2bc, 0xec424): scalar-VFP
// float loops that Unicorn executes as one softfloat helper call per instruction.
//
// port64/scripts/cri_emu/hle/lift_cri.py recompiles exactly those functions (plus their bl
// callees) with port64/bcrecomp's instruction emitter into cri_hle_gen.c. At load time each
// entry is overwritten with `ldr pc, [pc, #-4]; .word <thunk>`; the thunk's host function
// runs the lifted code on a BCRCpu built from the guest registers. Guest memory is host memory
// in this emulator (guest address == host address), so the lifted code's arena is NULL.
//
// Safety: the patch is applied only when the first two words of every entry match the
// library the code was lifted from, and `armhost.crihle=0` (system property
// debug.armhost.crihle=0) disables it entirely.
// The lifted code must round like the guest: one IEEE operation per guest instruction.
#pragma clang fp contract(off)
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif
#include <unicorn/unicorn.h>
#include "emu.h"
#include "hostlibc.h"
#include "thunks.h"
#include <stdio.h>
#ifdef __ANDROID__
#include <android/log.h>
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "armhost", __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "armhost", __VA_ARGS__)
#else
#define LOGE(...) (fprintf(stderr, __VA_ARGS__), fputc(10, stderr))
#define LOGI(...) (fprintf(stderr, __VA_ARGS__), fputc(10, stderr))
#endif

// bcrecomp's runtime header declares functions this file never links against; keep the
// names private so they cannot interpose on the recompiled libBattleCore's symbols.
#define bcr_trap crihle_bcr_trap
#define bcr_arena crihle_bcr_arena_unused
#define bcr_dispatch crihle_bcr_dispatch_unused
#define bcr_rsqrte_lut crihle_bcr_rsqrte_lut_unused
#include "bcrecomp_rt.h"

// Reached only through data that the descent decoded after a call to a noreturn function
// (__stack_chk_fail): never executed, but it must link.
__attribute__((visibility("hidden"))) uint32_t bcr_trap(BCRCpu *cpu, uint32_t rva, const char *desc) {
    (void)cpu;
    LOGE("crihle: trap at +%#x (%s)", rva, desc);
    abort();
}

static uint32_t HB;   // guest base of libcri_arm32.so (lifted constants are HB-relative)
#include "../hle/cri_hle_gen.c"


#define HLE_SENTINEL 0xFFFF0000u
#define NENT (sizeof hle_entries / sizeof hle_entries[0])
#define NINDEX (sizeof hle_index / sizeof hle_index[0])

static emu *hle_emu;
static uint32_t hle_thunk[NENT];
static int hle_on;
static volatile uint64_t hle_calls[NENT], hle_imports, hle_fail;

// Exact lookup: lifted functions share tail code (libgcc's divmod helpers), so a chunk's
// address range can cover instructions it does not contain.
static BCRChunkFn chunk_for(uint32_t pc) {
    uint32_t off = (pc & ~1u) - HB;
    size_t lo = 0, hi = NINDEX;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (hle_index[m].rva < off) lo = m + 1; else hi = m;
    }
    return lo < NINDEX && hle_index[lo].rva == off ? hle_chunk_fns[hle_index[lo].chunk] : NULL;
}

// A lifted function reached an import (through its lifted PLT stub): run the import's host
// function exactly like the thunk hook would, then continue at the return address.
static int run_import(emu_cpu *c, BCRCpu *cpu, uint32_t addr) {
    thunk_entry *t = thunk_lookup(&hle_emu->thunks, addr);
    if (!t || t->is_code) return 0;
    uint32_t sa[4], ssp = c->sp, slr = c->lr, spc = c->pc, sret = c->ret, sret2 = c->ret2;
    memcpy(sa, c->arg, sizeof sa);
    memcpy(c->arg, cpu->r, 4 * sizeof(uint32_t));
    c->sp = cpu->r[13]; c->lr = cpu->r[14]; c->pc = addr; c->ret = c->ret2 = 0;
    host_call(hle_emu, t);
    cpu->r[0] = c->ret; cpu->r[1] = c->ret2;
    memcpy(c->arg, sa, sizeof sa);
    c->sp = ssp; c->lr = slr; c->pc = spc; c->ret = sret; c->ret2 = sret2;
    hle_imports++;
    return 1;
}

static uint32_t h_crihle(emu *e) {
    (void)e;
    emu_cpu *c = armhost_cpu;
    int idx = -1;
    for (size_t i = 0; i < NENT; i++) if (hle_thunk[i] == c->pc) { idx = (int)i; break; }
    if (idx < 0) { LOGE("crihle: thunk %#x is not an HLE entry", c->pc); return 0; }
    hle_calls[idx]++;

    BCRCpu cpu;
    memset(&cpu, 0, sizeof cpu);
    memcpy(cpu.r, c->arg, 4 * sizeof(uint32_t));
    uc_reg_read(c->uc, UC_ARM_REG_R12, &cpu.r[12]);
    cpu.r[13] = c->sp;
    cpu.r[14] = HLE_SENTINEL;
    // AAPCS-VFP internal calls may pass floats in s0-s15: hand d0-d7 over and back.
    for (int i = 0; i < 8; i++) uc_reg_read(c->uc, UC_ARM_REG_D0 + i, &cpu.vfp.d[i]);
    uc_reg_read(c->uc, UC_ARM_REG_FPSCR, &cpu.fpscr);

    uint32_t pc = HB + hle_entries[idx].rva;
    for (;;) {
        if ((pc & ~1u) == HLE_SENTINEL) break;
        BCRChunkFn fn = chunk_for(pc);
        if (fn) { pc = fn(&cpu, NULL, pc); continue; }
        if (run_import(c, &cpu, pc & ~1u)) { pc = cpu.r[14]; continue; }
        hle_fail++;
        LOGE("crihle: lifted code of %#x left the lifted set at %#x (lr=%#x) - guest state is "
             "now undefined", hle_entries[idx].rva, pc, cpu.r[14]);
        abort();
    }
    for (int i = 0; i < 8; i++) uc_reg_write(c->uc, UC_ARM_REG_D0 + i, &cpu.vfp.d[i]);
    c->ret2 = cpu.r[1];
    return cpu.r[0];
}

host_fn crihle_lookup(const char *name) {
    return strncmp(name, "__crihle_", 9) ? NULL : h_crihle;
}

static int prop_off(void) {
#ifdef __ANDROID__
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("debug.armhost.crihle", v);
    return v[0] == '0';
#else
    const char *v = getenv("CRIHLE");   // host test: CRIHLE=0 runs everything emulated
    return v && v[0] == '0';
#endif
}

// Called after emu_load(), before any guest code of the library has run.
void crihle_install(emu *e, uint32_t base) {
    if (prop_off()) { LOGI("crihle: disabled by debug.armhost.crihle=0"); return; }
    for (size_t i = 0; i < NENT; i++) {
        uint32_t w[2];
        memcpy(w, (const void *)(uintptr_t)(base + hle_entries[i].rva), 8);
        if (w[0] != hle_entries[i].w0 || w[1] != hle_entries[i].w1) {
            LOGE("crihle: entry +%#x does not match the lifted library (%08x %08x): HLE off",
                 hle_entries[i].rva, w[0], w[1]);
            return;
        }
    }
    hle_emu = e;
    HB = base;
    for (size_t i = 0; i < NENT; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "__crihle_%06x", hle_entries[i].rva);
        hle_thunk[i] = thunk_get(&e->thunks, nm);
        if (!hle_thunk[i]) { LOGE("crihle: thunk table full: HLE off"); return; }
    }
    for (size_t i = 0; i < NENT; i++) {
        uint32_t patch[2] = { 0xE51FF004u /* ldr pc, [pc, #-4] */, hle_thunk[i] };
        memcpy((void *)(uintptr_t)(base + hle_entries[i].rva), patch, 8);
    }
    hle_on = 1;
    LOGI("crihle: %zu CRI DSP functions run natively (base %#x)", NENT, base);
}

void crihle_stats(void) {
    if (!hle_on) return;
    char line[512]; int n = 0;
    for (size_t i = 0; i < NENT && n < (int)sizeof line - 32; i++)
        n += snprintf(line + n, sizeof line - n, " %x=%llu", hle_entries[i].rva,
                      (unsigned long long)hle_calls[i]);
    LOGI("crihle: calls%s imports=%llu", line, (unsigned long long)hle_imports);
}
