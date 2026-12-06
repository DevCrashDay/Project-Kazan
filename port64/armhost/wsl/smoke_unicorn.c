/* Smoke test: prove the native Unicorn build can execute ARM32 (A32 + Thumb)
 * code from a normal C program. This is the "C runtime can run guest code"
 * milestone that the sandbox previously blocked. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

#define CK(expr) do { uc_err e_ = (expr); if (e_) { \
    printf("  %s -> %s\n", #expr, uc_strerror(e_)); rc = 1; goto done; } } while (0)

static int run_a32(void) {
    uc_engine *uc;
    uc_err err = uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc);
    if (err) { printf("A32: uc_open failed: %s\n", uc_strerror(err)); return 1; }

    uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL);
    /* mov r0, #0x2a ; bx lr */
    uint32_t code[2] = { 0xE3A0002A, 0xE12FFF1E };
    uc_mem_write(uc, 0x1000, code, sizeof code);

    uint32_t sp = 0x1FF0, r0 = 0;
    uc_reg_write(uc, UC_ARM_REG_SP, &sp);
    uc_emu_start(uc, 0x1000, 0x1008, 0, 0);
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    printf("A32  r0=%#x (want 0x2a)  %s\n", r0, r0 == 0x2a ? "OK" : "FAIL");
    uc_close(uc);
    return r0 == 0x2a ? 0 : 1;
}

static int run_thumb(void) {
    uc_engine *uc;
    uc_err err = uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc);
    if (err) { printf("Thumb: uc_open failed: %s\n", uc_strerror(err)); return 1; }

    uc_mem_map(uc, 0x3000, 0x1000, UC_PROT_ALL);
    /* movs r0, #0x2a ; bx lr  (thumb) */
    uint16_t code[2] = { 0x202A, 0x4770 };
    uc_mem_write(uc, 0x3000, code, sizeof code);

    uint32_t sp = 0x3FF0, r0 = 0;
    uc_reg_write(uc, UC_ARM_REG_SP, &sp);
    /* bit0 of the start address selects Thumb */
    uc_emu_start(uc, 0x3001, 0x3004, 0, 0);
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    printf("THM  r0=%#x (want 0x2a)  %s\n", r0, r0 == 0x2a ? "OK" : "FAIL");
    uc_close(uc);
    return r0 == 0x2a ? 0 : 1;
}

static int run_vfp(void) {
    int rc = 0;
    uc_engine *uc;
    uc_err err = uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc);
    if (err) { printf("VFP: uc_open failed: %s\n", uc_strerror(err)); return 1; }

    /* Cortex-A15 gives Thumb-2 and VFP; enable the coprocessors by hand the
     * same way the Python runtime had to. */
    err = uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A15);
    printf("  set_cpu_model -> %s\n", uc_strerror(err));
    uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &(uint32_t){ 0x00F00000 });
    uc_reg_write(uc, UC_ARM_REG_FPEXC, &(uint32_t){ 0x40000000 });

    CK(uc_mem_map(uc, 0x5000, 0x1000, UC_PROT_ALL));
    /* vmov.f32 s0, #1.0 ; vmov r0, s0 ; bx lr */
    uint32_t code[3] = { 0xEEB70A00, 0xEE100A10, 0xE12FFF1E };
    CK(uc_mem_write(uc, 0x5000, code, sizeof code));

    uint32_t sp = 0x5FF0, r0 = 0xdead;
    uint32_t lr = 0x500C;           /* so "bx lr" lands on the end address */
    uc_reg_write(uc, UC_ARM_REG_SP, &sp);
    uc_reg_write(uc, UC_ARM_REG_LR, &lr);
    err = uc_emu_start(uc, 0x5000, 0x500C, 0, 0);
    if (err) {
        uint32_t pc = 0;
        uc_reg_read(uc, UC_ARM_REG_PC, &pc);
        printf("  emu failed=%s at pc=%#x\n", uc_strerror(err), pc);
        rc = 1;
        goto done;
    }
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    printf("VFP  r0=%#x (want 0x3f800000)  %s\n", r0, r0 == 0x3f800000u ? "OK" : "FAIL");
    rc = r0 == 0x3f800000u ? 0 : 1;

done:
    uc_close(uc);
    return rc;
}

int main(void) {
    unsigned major, minor;
    uc_version(&major, &minor);
    printf("unicorn %u.%u\n", major, minor);
    int bad = 0;
    bad |= run_a32();
    bad |= run_thumb();
    bad |= run_vfp();
    printf("%s\n", bad ? "SMOKE_FAIL" : "SMOKE_OK");
    return bad;
}
