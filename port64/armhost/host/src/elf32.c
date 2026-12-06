// ELF32 loader core - implementation. See elf32.h.
//
// Convention: every address that comes out of the dynamic section (DT_STRTAB,
// DT_SYMTAB, DT_REL, r_offset, ...) is a *virtual address relative to the image
// base*, exactly as stored in the file. The caller maps the image at `base`, so
// the host address of such a value is `image + value`.

#include "elf32.h"

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

// Round 157: the loader's guest-pointer range rule. Every address this file takes
// out of the image (DT_STRTAB, DT_SYMTAB, DT_HASH, a symbol index, r_offset, a
// name offset) is a guest pointer that will be dereferenced on the host. The
// phone crash is one of these below the arena base; refusing it here turns a wild
// host read into a counted, named event.
int elf32_in_image(const elf32_info *info, uint32_t vaddr, uint32_t len) {
    if (!info || !info->image_hi) return 0;
    if (vaddr < info->image_lo) return 0;
    if (len > info->image_hi - vaddr) return 0;    // overflow-safe
    return 1;
}

static void elf32_bad_ptr(const elf32_info *info, uint32_t vaddr, uint32_t len,
                          const char *what) {
    elf32_info *i = (elf32_info *)info;            // counter, not the layout
    if (!i) return;
    i->bad_ptr++;
    if (i->on_bad) i->on_bad(i->on_bad_ctx, vaddr, len, what);
}

int elf32_validate(const uint8_t *file, size_t size) {
    if (!file || size < ELF32_EHDR_SIZE) return -1;
    if (file[0] != 0x7f || file[1] != 'E' || file[2] != 'L' || file[3] != 'F')
        return -2;
    if (file[4] != 1) return -3;          // not ELF32
    if (file[5] != 1) return -4;          // not little-endian
    if (rd16(file + 18) != 40) return -5; // not ARM
    if (rd16(file + 40) < ELF32_PHDR_SIZE) return -6;
    return 0;
}

// Virtual address of PT_DYNAMIC, 0 when absent.
static uint32_t dyn_vaddr(const uint8_t *image) {
    uint32_t phoff = rd32(image + 28);
    uint16_t phnum = rd16(image + 44);
    uint16_t phentsize = rd16(image + 42);
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = image + phoff + (uint32_t)i * phentsize;
        if (rd32(ph) == PT_DYNAMIC) return rd32(ph + 8);   // p_vaddr
    }
    return 0;
}

int elf32_parse(const uint8_t *image, uint32_t base, elf32_info *out) {
    if (!image || !out) return -1;
    uint32_t dv = dyn_vaddr(image);
    if (!dv) return -3;

    // Round 157: the window every later dereference is checked against.
    uint32_t span_lo = 0, span_hi = 0;
    if (elf32_load_span(image, &span_lo, &span_hi)) return -3;
    uint32_t bad_before = out->bad_ptr;
    void (*on_bad)(void *, uint32_t, uint32_t, const char *) = out->on_bad;
    void *on_bad_ctx = out->on_bad_ctx;
    out->image_lo = span_lo;
    out->image_hi = span_hi;
    out->bad_ptr = bad_before;
    out->on_bad = on_bad;
    out->on_bad_ctx = on_bad_ctx;
    if (!elf32_in_image(out, dv, 8)) {
        elf32_bad_ptr(out, dv, 8, "PT_DYNAMIC");
        return -3;
    }

    uint32_t strtab = 0, symtab = 0, hash = 0;
    // Bounded walk: a dynamic table with no DT_NULL used to run off the image.
    uint32_t max_ent = (out->image_hi - dv) / 8;
    for (uint32_t i = 0; i < max_ent; i++) {
        const uint8_t *p = image + dv + i * 8;
        uint32_t tag = rd32(p);
        uint32_t val = rd32(p + 4);
        if (tag == DT_NULL) break;
        switch (tag) {
            case DT_STRTAB: strtab = val; break;
            case DT_SYMTAB: symtab = val; break;
            case DT_HASH: hash = val; break;
            default: break;
        }
    }
    if (!strtab || !symtab) return -4;
    if (!elf32_in_image(out, strtab, 1)) {
        elf32_bad_ptr(out, strtab, 1, "DT_STRTAB");
        return -4;
    }
    if (!elf32_in_image(out, symtab, ELF32_SYM_SIZE)) {
        elf32_bad_ptr(out, symtab, ELF32_SYM_SIZE, "DT_SYMTAB");
        return -4;
    }

    uint32_t nsyms = 0;
    if (hash) {
        if (elf32_in_image(out, hash, 8))
            nsyms = rd32(image + hash + 4);   // nchain
        else
            elf32_bad_ptr(out, hash, 8, "DT_HASH");
    }
    if (!nsyms && strtab > symtab) nsyms = (strtab - symtab) / ELF32_SYM_SIZE;
    // A bogus nchain must not turn into a walk past the image.
    {
        uint32_t room = (out->image_hi - symtab) / ELF32_SYM_SIZE;
        if (nsyms > room) {
            elf32_bad_ptr(out, symtab + room * ELF32_SYM_SIZE, 0, "DT_HASH nchain");
            nsyms = room;
        }
    }

    out->base = base;
    out->symtab = symtab;
    out->strtab = strtab;
    out->nsyms = nsyms;
    return 0;
}

const char *elf32_sym_name(const uint8_t *image, const elf32_info *info,
                           uint32_t index) {
    if (!info || index >= info->nsyms) return 0;
    uint32_t sym = info->symtab + index * ELF32_SYM_SIZE;
    if (!elf32_in_image(info, sym, ELF32_SYM_SIZE)) {
        elf32_bad_ptr(info, sym, ELF32_SYM_SIZE, "symtab entry");
        return "";
    }
    uint32_t name_off = rd32(image + sym);
    if (!name_off) return "";
    uint32_t at = info->strtab + name_off;
    if (!elf32_in_image(info, at, 1)) {
        elf32_bad_ptr(info, at, 1, "strtab name");
        return "";
    }
    // Bound the string itself to the image: strcmp/strstr on it must not walk off.
    uint32_t room = info->image_hi - at;
    const char *s = (const char *)(image + at);
    for (uint32_t i = 0; i < room; i++)
        if (!s[i]) return s;
    elf32_bad_ptr(info, at, room, "strtab string (unterminated)");
    return "";
}

uint32_t elf32_sym_addr(const uint8_t *image, const elf32_info *info,
                        uint32_t index, elf32_resolver resolve, void *ctx) {
    if (!info || index == 0 || index >= info->nsyms) return 0;
    uint32_t sym = info->symtab + index * ELF32_SYM_SIZE;
    if (!elf32_in_image(info, sym, ELF32_SYM_SIZE)) {
        elf32_bad_ptr(info, sym, ELF32_SYM_SIZE, "symtab entry (addr)");
        return 0;
    }
    uint32_t value = rd32(image + sym + 4);
    uint16_t shndx = rd16(image + sym + 14);
    if (shndx != 0) return info->base + value;
    const char *name = elf32_sym_name(image, info, index);
    if (!name || !*name) return 0;
    return resolve ? resolve(ctx, name) : 0;
}

static int apply_table(uint8_t *image, elf32_info *info, uint32_t table_vaddr,
                       uint32_t count, elf32_resolver resolve, void *ctx,
                       uint32_t *unhandled) {
    for (uint32_t i = 0; i < count; i++) {
        uint32_t rel = table_vaddr + i * ELF32_REL_SIZE;
        if (!elf32_in_image(info, rel, ELF32_REL_SIZE)) {
            elf32_bad_ptr(info, rel, ELF32_REL_SIZE, "relocation entry");
            return -1;
        }
        uint32_t r_offset = rd32(image + rel);
        uint32_t r_info = rd32(image + rel + 4);
        uint32_t type = r_info & 0xff;
        uint32_t sym = r_info >> 8;
        uint32_t where = r_offset;          // vaddr, relative to the image
        if (!elf32_in_image(info, where, 4)) {
            // Round 157: the relocation target is a guest pointer. Writing through
            // a wild one is the phone-crash shape; skip it, count it, name it.
            elf32_bad_ptr(info, where, 4, "relocation r_offset");
            continue;
        }
        uint32_t cur = rd32(image + where);
        uint32_t s = elf32_sym_addr(image, info, sym, resolve, ctx);
        uint32_t value;
        switch (type) {
            case R_ARM_NONE: continue;
            case R_ARM_ABS32: value = s + cur; break;
            case R_ARM_RELATIVE: value = info->base + cur; break;
            case R_ARM_GLOB_DAT:
            case R_ARM_JUMP_SLOT: value = s; break;
            default:
                if (unhandled) (*unhandled)++;
                continue;
        }
        wr32(image + where, value);
    }
    return 0;
}

int elf32_relocate(uint8_t *image, elf32_info *info, elf32_resolver resolve,
                   void *ctx, uint32_t *unhandled_types) {
    if (!image || !info) return -1;
    uint32_t dv = dyn_vaddr(image);
    if (!dv) return -2;

    uint32_t rel = 0, relsz = 0, jmprel = 0, pltrelsz = 0;
    uint32_t max_ent = (info->image_hi > dv) ? (info->image_hi - dv) / 8 : 0;
    for (uint32_t i = 0; i < max_ent; i++) {
        const uint8_t *p = image + dv + i * 8;
        uint32_t tag = rd32(p);
        uint32_t val = rd32(p + 4);
        if (tag == DT_NULL) break;
        switch (tag) {
            case DT_REL: rel = val; break;
            case DT_RELSZ: relsz = val; break;
            case DT_JMPREL: jmprel = val; break;
            case DT_PLTRELSZ: pltrelsz = val; break;
            default: break;
        }
    }

    int applied = 0;
    if (rel && relsz) {
        applied += (int)(relsz / ELF32_REL_SIZE);
        apply_table(image, info, rel, relsz / ELF32_REL_SIZE, resolve, ctx,
                    unhandled_types);
    }
    if (jmprel && pltrelsz) {
        applied += (int)(pltrelsz / ELF32_REL_SIZE);
        apply_table(image, info, jmprel, pltrelsz / ELF32_REL_SIZE, resolve, ctx,
                    unhandled_types);
    }
    return applied;
}

int elf32_dyn_value(const uint8_t *image, uint32_t base, uint32_t tag,
                    uint32_t *out) {
    uint32_t dv = dyn_vaddr(image);
    (void)base;
    if (!dv) return 0;
    // Round 157: bounded walk (the image span is not known here, so use the phdrs).
    uint32_t lo = 0, hi = 0;
    if (elf32_load_span(image, &lo, &hi) || dv < lo || dv >= hi) return 0;
    uint32_t max_ent = (hi - dv) / 8;
    for (uint32_t i = 0; i < max_ent; i++) {
        const uint8_t *p = image + dv + i * 8;
        uint32_t t = rd32(p);
        if (t == DT_NULL) break;
        if (t == tag) { if (out) *out = rd32(p + 4); return 1; }
    }
    return 0;
}

int elf32_load_span(const uint8_t *image, uint32_t *out_min,
                    uint32_t *out_end) {
    uint32_t phoff = rd32(image + 28);
    uint16_t phnum = rd16(image + 44);
    uint16_t phentsize = rd16(image + 42);
    uint32_t lo = 0xffffffffu, hi = 0;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = image + phoff + (uint32_t)i * phentsize;
        if (rd32(ph) != PT_LOAD) continue;
        uint32_t vaddr = rd32(ph + 8);
        uint32_t memsz = rd32(ph + 20);
        if (vaddr < lo) lo = vaddr;
        if (vaddr + memsz > hi) hi = vaddr + memsz;
    }
    if (hi <= lo) return -1;
    if (out_min) *out_min = lo;
    if (out_end) *out_end = hi;
    return 0;
}

int elf32_exidx(const uint8_t *image, uint32_t base, uint32_t *out_addr,
                uint32_t *out_count) {
    if (!image) return 0;
    uint32_t phoff = rd32(image + 28);
    uint16_t phnum = rd16(image + 44);
    uint16_t phentsize = rd16(image + 42);
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = image + phoff + (uint32_t)i * phentsize;
        if (rd32(ph) != PT_ARM_EXIDX) continue;
        if (out_addr) *out_addr = base + rd32(ph + 8);
        if (out_count) *out_count = rd32(ph + 20) / 8;   // p_filesz / entry
        return 1;
    }
    return 0;
}
