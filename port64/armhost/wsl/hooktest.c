/* Hook test: does UC_HOOK_CODE fire for instructions in a mapped region? */
#include <stdio.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

static int hits;
static void on_code(uc_engine *uc, uint64_t address, uint32_t size, void *user) {
    (void)uc; (void)size; (void)user;
    hits++;
    printf("  hook pc=%#llx\n", (unsigned long long)address);
}

int main(void) {
    uc_engine *uc;
    if (uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc)) return 1;
    uc_mem_map(uc, 0x1000, 0x1000, UC_PROT_ALL);
    uint32_t code[3] = { 0xE3A0002A, 0xE3A01007, 0xE12FFF1E };
    uc_mem_write(uc, 0x1000, code, sizeof code);

    uc_hook hh;
    uc_err err = uc_hook_add(uc, &hh, UC_HOOK_CODE, (void *)on_code, NULL, 1, 0x1000, 0x1fff);
    printf("hook_add(0x1000-0x1fff) -> %s\n", uc_strerror(err));

    hits = 0;
    uint32_t sp = 0x1ff0, lr = 0x1010;
    uc_reg_write(uc, UC_ARM_REG_SP, &sp);
    uc_reg_write(uc, UC_ARM_REG_LR, &lr);
    err = uc_emu_start(uc, 0x1000, 0x1010, 0, 0);
    printf("run1 -> %s, hits=%d\n", uc_strerror(err), hits);

    uc_hook h2;
    err = uc_hook_add(uc, &h2, UC_HOOK_CODE, (void *)on_code, NULL, 1, 0x01000000ull, 0x5fffffffull);
    printf("hook_add(range) -> %s\n", uc_strerror(err));
    hits = 0;
    err = uc_emu_start(uc, 0x1000, 0x1010, 0, 0);
    printf("run2 -> %s, hits=%d\n", uc_strerror(err), hits);
    uc_close(uc);
    return 0;
}
