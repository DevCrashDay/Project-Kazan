// ELF32 loader core for the 64-bit host runtime.
//
// Mirrors the logic validated in port64/re/arm32lab/armrun.py: the guest image is
// mapped by the caller (Unicorn or, on a device, mmap), and this file does the
// format work - validation, dynamic table lookup, symbol resolution and
// relocation - with no dependency on the emulator.

#ifndef ARMHOST_ELF32_H
#define ARMHOST_ELF32_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ELF32_EHDR_SIZE 52
#define ELF32_PHDR_SIZE 32
#define ELF32_SYM_SIZE 16
#define ELF32_REL_SIZE 8

#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PT_ARM_EXIDX 0x70000001

#define DT_NULL 0
#define DT_PLTRELSZ 2
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_INIT 12
#define DT_REL 17
#define DT_RELSZ 18
#define DT_JMPREL 23
#define DT_INIT_ARRAY 25
#define DT_INIT_ARRAYSZ 27

#define R_ARM_NONE 0
#define R_ARM_ABS32 2
#define R_ARM_GLOB_DAT 21
#define R_ARM_JUMP_SLOT 22
#define R_ARM_RELATIVE 23

typedef struct {
    uint32_t base;      // where the image is mapped
    uint32_t symtab;    // resolved absolute addresses
    uint32_t strtab;
    uint32_t nsyms;
    // Round 157: the vaddr window of the file image (relative to `base`) that is
    // safe to dereference, and the number of dereferences refused because they
    // were outside it. A guest pointer below the arena base was dereferenced
    // during libmono's load on the phone; every loader-side guest pointer now goes
    // through elf32_in_image()/emu's guest_ptr_ok() and a refusal is counted and
    // logged ("loader: bad-guest-ptr=N") instead of faulting.
    uint32_t image_lo;
    uint32_t image_hi;
    uint32_t bad_ptr;
    void (*on_bad)(void *ctx, uint32_t vaddr, uint32_t len, const char *what);
    void *on_bad_ctx;
} elf32_info;

// Resolves an undefined symbol to a host address. Returns 0 when unresolved.
typedef uint32_t (*elf32_resolver)(void *ctx, const char *name);

// Validates an ELF32 little-endian ARM shared object. Returns 0 on success.
int elf32_validate(const uint8_t *file, size_t size);

// Fills in symtab/strtab/nsyms. `image` is the mapped copy at `base`.
int elf32_parse(const uint8_t *image, uint32_t base, elf32_info *out);

// Reads the symbol name at `index`. Returns NULL when out of range.
const char *elf32_sym_name(const uint8_t *image, const elf32_info *info,
                           uint32_t index);

// Returns the absolute address of symbol `index`: base + st_value for a
// defined symbol, resolver(name) for an undefined one, 0 when unresolved.
uint32_t elf32_sym_addr(const uint8_t *image, const elf32_info *info,
                        uint32_t index, elf32_resolver resolve, void *ctx);

// Applies DT_REL and DT_JMPREL relocations in place. Returns the number of
// relocations applied, or -1 on a malformed table.
int elf32_relocate(uint8_t *image, elf32_info *info, elf32_resolver resolve,
                   void *ctx, uint32_t *unhandled_types);

// Reads one DT_ tag out of PT_DYNAMIC. Returns 1 when found.
int elf32_dyn_value(const uint8_t *image, uint32_t base, uint32_t tag,
                    uint32_t *out);

// Reads the p_vaddr/p_memsz of the first PT_LOAD covering offset 0, which is the
// minimum address the image needs. Returns 0 on success.
int elf32_load_span(const uint8_t *image, uint32_t *out_vaddr,
                    uint32_t *out_memsz);

// Round 157: is `vaddr` (image-relative) inside the loaded image, for a read of
// `len` bytes? Exposed so the loader in emu.c can share the same rule.
int elf32_in_image(const elf32_info *info, uint32_t vaddr, uint32_t len);

// Locates .ARM.exidx. It must stay at its link-time address because every entry
// is a pair of PREL31 (pc-relative) words. Returns 1 and fills out_addr/out_count
// when present.
int elf32_exidx(const uint8_t *image, uint32_t base, uint32_t *out_addr,
                uint32_t *out_count);

#ifdef __cplusplus
}
#endif

#endif  // ARMHOST_ELF32_H
