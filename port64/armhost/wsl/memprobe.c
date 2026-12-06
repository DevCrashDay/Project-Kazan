// Round 157b analysis (no device): what a *block that touches guest memory* costs
// inside this Unicorn, on this host CPU.
//
// The 157 captures say a render-thread block is 13.6 instructions of which 5.3 are
// guest loads/stores, and that a frame costs ~170 ns per block. The blockbench in
// the runtime priced a memory-free block at 0.9 ns (2 insn) and 7.8 ns (32 insn),
// so the money must be in the loads and stores. This program measures that
// directly, with the same Unicorn 2.0.1 built for linux-x86_64 (the host BlueStacks
// runs on), so no device is needed:
//
//   A  alu       subs;bne                        (baseline, no memory)
//   B  ldr-hit   subs;ldr;bne, one page          (every access TLB-hits)
//   C  ldr-64    subs;ldr;add r2,#64;bne         (one new 4 KiB page per 64 accesses)
//   D  ldr-page  subs;ldr;add r2,#4096;bne       (one new page per access = fill)
//   E  hot-block 13 insn, 6 mem ops, one page    (the measured shape)
//   F  walk-block the same + add r2,#64          (the measured shape, walking pages)
//
// and then the same B/E with a UC_HOOK_MEM_READ|WRITE counter installed, which is
// the cheapest instrument that can count guest accesses from our runtime (it is
// what armhost.memcount=1 would use), so its per-access cost is measured too.
//
// Build (WSL):  gcc -O2 -o memprobe port64/armhost/wsl/memprobe.c \
//                   -I$HOME/work/unicorn/include \
//                   $HOME/work/unicorn/build-linux-x86_64/libunicorn.so
// Run:          LD_LIBRARY_PATH=$HOME/work/unicorn/build-linux-x86_64 ./memprobe
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unicorn/unicorn.h>

#define BASE   0x80000000ull
#define MAPSZ  (64ull << 20)
#define CODE   0x80000000u
#define DATA   0x80400000u          // 4 MiB in, inside the same mapping
#define SENT   0x8000f000u          // unreachable code address, only the `until`

static uint8_t *mem;

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

// --- the loops -------------------------------------------------------------
#define SUBS_R0_1  0xE2500001u
#define BNE_M4     0x1AFFFFFCu   // bne pc-16
#define BNE_M5     0x1AFFFFFBu   // bne pc-20
#define BNE_M3     0x1AFFFFFDu   // bne pc-12
#define BX_LR      0xE12FFF1Eu
#define LDR_R1_R2  0xE5921000u
#define LDR_R1_R2_4 0xE5921004u
#define STR_R1_R2  0xE5821000u
#define STR_R1_R2_4 0xE5821004u
#define STR_R3_R2_8 0xE5823008u
#define ADD_R2_64  0xE2822040u
#define ADD_R2_4K  0xE2822A01u
#define MOV_R4_LSL1 0xE1A04084u
#define ADD_R5_7   0xE2855007u
#define EOR_R6_R7  0xE0266007u
#define ADD_R4_3   0xE2844003u
#define EOR_R5_R6  0xE0255006u

enum { L_ALU, L_LDR_HIT, L_LDR_64, L_LDR_PAGE, L_HOT, L_WALK, L_N };

struct loop {
    const char *name;
    uint32_t pc;
    uint32_t insn, memops;
} loops[L_N] = {
    { "A alu        subs;bne",          0, 2, 0 },
    { "B ldr-hit    subs;ldr;bne",      0, 3, 1 },
    { "C ldr-64     +add r2,#64",       0, 4, 1 },
    { "D ldr-page   +add r2,#4096",     0, 4, 1 },
    { "E hot-block  13 insn, 6 mem",    0, 13, 6 },
    { "F walk-block same +add r2,#64",  0, 14, 6 },
};

static uint64_t hook_reads, hook_writes;
static void hook_mem(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                     int64_t value, void *user) {
    (void)uc; (void)addr; (void)size; (void)value; (void)user;
    if (type == UC_MEM_WRITE) hook_writes++;
    else hook_reads++;
}

static void emit(uint32_t *p, int n, const uint32_t *words) {
    memcpy(p, words, n * 4);
}

// Emit one self-looping block: `body` (bne -> block start) then `bx lr`. The
// branch offset is computed from the block's own length, so a miscounted word
// cannot turn into a wild jump.
static int emit_loop(uint32_t *p, const uint32_t *body, int nbody) {
    memcpy(p, body, nbody * 4);
    // bne at index nbody-1, PC = block + 4*(nbody-1) + 8, target = block.
    int32_t off = -(int32_t)(4 * (nbody - 1) + 8);
    p[nbody - 1] = 0x1A000000u | ((uint32_t)(off >> 2) & 0xFFFFFFu);
    p[nbody] = BX_LR;
    return nbody + 1;                    // including the bx lr
}

// Run one loop for `iters` iterations; returns ns and sets *blocks.
static int64_t run(uc_engine *uc, int which, uint32_t iters, uint32_t data) {
    uint32_t r0 = iters, r2 = data, r1 = 0, r3 = 0x12345678;
    uint32_t r4 = 1, r5 = 2, r6 = 3, r7 = 4, lr = SENT;
    uc_reg_write(uc, UC_ARM_REG_R0, &r0);
    uc_reg_write(uc, UC_ARM_REG_R1, &r1);
    uc_reg_write(uc, UC_ARM_REG_R2, &r2);
    uc_reg_write(uc, UC_ARM_REG_R3, &r3);
    uc_reg_write(uc, UC_ARM_REG_R4, &r4);
    uc_reg_write(uc, UC_ARM_REG_R5, &r5);
    uc_reg_write(uc, UC_ARM_REG_R6, &r6);
    uc_reg_write(uc, UC_ARM_REG_R7, &r7);
    uc_reg_write(uc, UC_ARM_REG_LR, &lr);
    int64_t t0 = now_ns();
    uc_err err = uc_emu_start(uc, loops[which].pc, SENT, 0, 0);
    int64_t t1 = now_ns();
    uint32_t left = 0;
    uc_reg_read(uc, UC_ARM_REG_R0, &left);
    if (err != UC_ERR_OK || left != 0)
        printf("   !! %s err=%s left=%u\n", loops[which].name,
               uc_strerror(err), left);
    return t1 - t0;
}

int main(int argc, char **argv) {
    uint32_t iters = argc > 1 ? (uint32_t)strtoul(argv[1], 0, 0) : 4000000;
    uc_engine *uc;
    uc_err err = uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc);
    if (err) { printf("uc_open: %s\n", uc_strerror(err)); return 1; }
    mem = calloc(1, MAPSZ);
    if (!mem) { printf("calloc\n"); return 1; }
    err = uc_mem_map_ptr(uc, BASE, MAPSZ, UC_PROT_ALL, mem);
    if (err) { printf("map: %s\n", uc_strerror(err)); return 1; }

    uint32_t *p = (uint32_t *)(void *)(mem + (CODE - BASE));
    loops[L_ALU].pc = CODE;
    emit(p, 3, (uint32_t[]){ SUBS_R0_1, BNE_M3, BX_LR });
    loops[L_LDR_HIT].pc = CODE + 0x100;
    emit(p + 0x40, 4, (uint32_t[]){ SUBS_R0_1, LDR_R1_R2, BNE_M4, BX_LR });
    loops[L_LDR_64].pc = CODE + 0x200;
    emit(p + 0x80, 5, (uint32_t[]){ SUBS_R0_1, LDR_R1_R2, ADD_R2_64, BNE_M5, BX_LR });
    loops[L_LDR_PAGE].pc = CODE + 0x300;
    emit(p + 0xc0, 5, (uint32_t[]){ SUBS_R0_1, LDR_R1_R2, ADD_R2_4K, BNE_M5, BX_LR });
    loops[L_HOT].pc = CODE + 0x400;
    emit(p + 0x100, 14, (uint32_t[]){ SUBS_R0_1, LDR_R1_R2, LDR_R1_R2_4, STR_R1_R2,
                                      STR_R3_R2_8, LDR_R1_R2_4, STR_R1_R2_4, MOV_R4_LSL1,
                                      ADD_R5_7, EOR_R6_R7, ADD_R4_3, EOR_R5_R6,
                                      BNE_M5, BX_LR });
    loops[L_WALK].pc = CODE + 0x500;
    emit(p + 0x140, 16, (uint32_t[]){ SUBS_R0_1, LDR_R1_R2, LDR_R1_R2_4, STR_R1_R2,
                                      STR_R3_R2_8, LDR_R1_R2_4, STR_R1_R2_4, MOV_R4_LSL1,
                                      ADD_R5_7, EOR_R6_R7, ADD_R4_3, EOR_R5_R6,
                                      ADD_R2_64, BNE_M5, BX_LR, BX_LR });

    // Warm-up (translation + TLB) for every loop.
    for (int i = 0; i < L_N; i++) run(uc, i, 200000, DATA + 0x1000);

    printf("memprobe: %u iterations per loop, one loop body = one translated block\n",
           iters);
    int64_t ns[L_N];
    for (int i = 0; i < L_N; i++) {
        int64_t best = 0;
        for (int rep = 0; rep < 2; rep++) {
            int64_t d = run(uc, i, iters, DATA + 0x1000);
            if (!best || d < best) best = d;
        }
        ns[i] = best;
        printf("  %-34s %8.4f s  %7.2f ns/block  %6.3f ns/insn  %7.2f ns/mem-op\n",
               loops[i].name, (double)best / 1e9, (double)best / iters,
               (double)best / iters / loops[i].insn,
               loops[i].memops ? (double)best / iters / loops[i].memops : 0.0);
    }
    printf("  per access, TLB hit  (B - A)          %7.2f ns\n",
           (double)(ns[L_LDR_HIT] - ns[L_ALU]) / iters);
    printf("  per access, 1 page/64 (C - A)         %7.2f ns\n",
           (double)(ns[L_LDR_64] - ns[L_ALU]) / iters);
    printf("  per access, 1 page/each (D - A)       %7.2f ns   <- softmmu fill\n",
           (double)(ns[L_LDR_PAGE] - ns[L_ALU]) / iters);
    printf("  hot block vs alu (E - A)              %7.2f ns for %d mem ops\n",
           (double)(ns[L_HOT] - ns[L_ALU]) / iters, loops[L_HOT].memops);
    printf("  walking block vs hot (F - E)          %7.2f ns for the same %d mem ops\n",
           (double)(ns[L_WALK] - ns[L_HOT]) / iters, loops[L_WALK].memops);

    // The counter instrument: UC_HOOK_MEM_READ|WRITE over the whole map.
    uc_hook h;
    if (uc_hook_add(uc, &h, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                    (void *)hook_mem, 0, 0, ~0ull) == UC_ERR_OK) {
        int64_t b = run(uc, L_LDR_HIT, iters, DATA + 0x1000);
        int64_t e = run(uc, L_HOT, iters, DATA + 0x1000);
        printf("  with a mem-hook counter:\n");
        printf("    B ldr-hit  %7.2f ns/block  (%7.2f ns/access)  reads=%llu\n",
               (double)b / iters, (double)(b - ns[L_LDR_HIT]) / iters,
               (unsigned long long)hook_reads);
        printf("    E hot      %7.2f ns/block  (%7.2f ns/access)\n",
               (double)e / iters, (double)(e - ns[L_HOT]) / iters);
        uc_hook_del(uc, h);
    } else {
        printf("  !! mem hook add failed\n");
    }
    uc_close(uc);
    free(mem);
    return 0;
}
